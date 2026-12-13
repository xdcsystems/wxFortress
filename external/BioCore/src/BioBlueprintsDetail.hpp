// BioCore - BioBlueprintsDetail.hpp: private record types of BioBlueprints.cpp (cell templates
// and the compartment under construction). Not part of the public include/BioCore interface.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "BioCore/BioModifiers.hpp"
#include "BioCore/BioTypes.hpp"

namespace BioCore {
namespace detail {

// ---- Template description ---------------------------------------------------------------------
struct ModSpec {
    uint8_t type;
    double density;
};

struct DirSpec {
    double x, y, z;
};

struct Template {
    const char* name;
    double soma_radius_um;
    const ModSpec* soma_mods;
    std::size_t n_soma_mods;
    double k2p_soma;
    double nalcn_soma;
    // lumped dendrite
    double dend_length_um;
    double dend_radius_um;
    DirSpec dend_dir;
    const ModSpec* dend_mods;
    std::size_t n_dend_mods;
    // axon
    DirSpec axon_dir;
    double ais_length_um;
    double axon_length_um;
    double axon_radius_um;
    const ModSpec* axon_mods;
    std::size_t n_axon_mods;
};

// ---- Construction helpers ----------------------------------------------------------------------
enum class Kind : uint8_t { Soma, Dendrite, Ais, Axon };

// One compartment under construction. `used` records which mechanism types are already on the
// segment, so each type is added at most once (Blueprint bug #3, structural guarantee).
struct Comp {
    uint32_t seg = kInvalidIndex;
    Kind kind = Kind::Soma;
    std::array<bool, kModTableSize> used{};
};

} // namespace detail
} // namespace BioCore
