// BioCore - BionCodec.hpp: strict little-endian .bion v14 binary codec.
//
// Hardening rules (match and exceed the upstream loader fuzz harness):
//   * explicit little-endian field readers, never reinterpret_cast of packed structs;
//   * all byte-size / offset arithmetic in uint64_t with an explicit 256 MiB cap before any
//     narrowing to size_t (32-bit size_t on MinGW i686 cannot overflow);
//   * std::isfinite() on every loaded floating-point value;
//   * strict bounds checks on segment / synapse / neuron indices and per-record counts.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "BioCore/BioTypes.hpp"

namespace BioCore {
namespace Bion {

inline constexpr uint32_t kMagic          = 0x42494F4Eu;  // bytes on disk: 4E 4F 49 42
inline constexpr uint32_t kVersion        = 14u;
inline constexpr uint32_t kVersionMin     = 10u;          // size-described formats only
inline constexpr uint64_t kMaxFileBytes   = 256ull * 1024ull * 1024ull;

inline constexpr uint64_t kHeaderSize          = 100u;
inline constexpr uint64_t kModifierSize        = 88u;
inline constexpr uint64_t kSegmentSize         = 3216u;
inline constexpr uint64_t kNeuronSize          = 24u;
inline constexpr uint64_t kIntraConnectionSize = 16u;
inline constexpr uint64_t kSynapseSize         = 1568u;
inline constexpr uint64_t kNucleusSize         = 500u;

inline constexpr int kMaxModifiersPerSegment = 32;
inline constexpr int kMaxPreAutoreceptors    = 8;
inline constexpr int kMaxPostReceptors       = 8;
inline constexpr int kMaxIntraPerSegment     = 16;

// NetworkHeader field offsets.
namespace HeaderOff {
inline constexpr std::size_t magic = 0, version = 4, mode = 8, diffusion_type = 9,
    num_neurons = 12, num_segments = 16, num_intra_connections = 20, num_synapses = 24,
    grid_dim_x = 28, grid_dim_y = 32, grid_dim_z = 36, voxel_size = 40, timestamp = 44,
    build_id = 52, num_nuclei = 68, nucleus_version = 72, file_sz_segment = 76,
    file_sz_synapse = 80, file_sz_nucleus = 84, file_sz_intraconnection = 88,
    file_sz_neuron = 92, file_sz_modifier = 96;
}
// Modifier field offsets.
namespace ModifierOff {
inline constexpr std::size_t type = 0, density = 8, state = 16, active_vars = 80, flags = 81;
}
// Segment field offsets.
namespace SegmentOff {
inline constexpr std::size_t id = 0, neuron_id = 4, position = 8, direction = 20, length = 32,
    radius = 36, V_m = 40, intra_ions = 48, extra_ions = 112, intra_nt = 176,
    neurotransmitter = 236, modifiers = 296, modifier_count = 3112, segment_type = 3113,
    ATP_level = 3120, temperature = 3124, I_buffer = 3128, transcription_signal = 3136,
    intra_connection_ids = 3140, intra_connection_count = 3204, ER_Ca2 = 3212;
}
// Neuron field offsets.
namespace NeuronOff {
inline constexpr std::size_t id = 0, segment_start = 4, segment_count = 8, soma_index = 12,
    threshold = 16, type = 20;
}
// IntraConnection field offsets.
namespace IntraOff {
inline constexpr std::size_t segment_a = 0, segment_b = 4, is_intracellular = 8;
}
// Synapse field offsets.
namespace SynapseOff {
inline constexpr std::size_t id = 0, pre_segment = 4, post_segment = 8, type = 12, weight = 16,
    delay = 20, pre_area = 24, post_area = 28, pre_autoreceptors = 32,
    pre_autoreceptor_count = 736, post_receptors = 744, post_receptor_count = 1448,
    release_probability = 1452, release_amount = 1456, cleft_neurotransmitter = 1460,
    facilitation = 1520, depression = 1524, tau_clearance = 1528, refractory = 1532,
    RRP = 1540, RRP_max = 1544, RRP_recovery = 1548, bouton_Ca = 1552, spine_Ca = 1556,
    spine_camkii = 1560, spine_calcineurin = 1564;
}

// ---- Little-endian primitive readers / writers (byte-wise, alignment-free) ----
inline uint16_t readU16LE(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}
inline uint32_t readU32LE(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
inline uint64_t readU64LE(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(readU32LE(p)) | (static_cast<uint64_t>(readU32LE(p + 4)) << 32);
}
inline float readF32LE(const uint8_t* p) noexcept {
    const uint32_t u = readU32LE(p);
    float f;
    std::memcpy(&f, &u, sizeof(f));
    return f;
}
inline double readF64LE(const uint8_t* p) noexcept {
    const uint64_t u = readU64LE(p);
    double d;
    std::memcpy(&d, &u, sizeof(d));
    return d;
}
inline void writeU32LE(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}
inline void writeU64LE(uint8_t* p, uint64_t v) noexcept {
    writeU32LE(p, static_cast<uint32_t>(v));
    writeU32LE(p + 4, static_cast<uint32_t>(v >> 32));
}
inline void writeF32LE(uint8_t* p, float f) noexcept {
    uint32_t u;
    std::memcpy(&u, &f, sizeof(u));
    writeU32LE(p, u);
}
inline void writeF64LE(uint8_t* p, double d) noexcept {
    uint64_t u;
    std::memcpy(&u, &d, sizeof(u));
    writeU64LE(p, u);
}

enum class Status : int8_t {   // codes 0 .. -13
    Ok = 0,
    TooSmall = -1,
    TooLarge = -2,
    BadMagic = -3,
    BadVersion = -4,
    ZeroSegments = -5,
    BadRecordSize = -6,
    Truncated = -7,
    BadConnection = -8,
    BadSynapse = -9,
    BadNeuron = -10,
    BadModifierCount = -11,
    NonFinite = -12,
    BadModifierType = -13
};

struct ModifierRecord {
    uint8_t type = 0;
    double density = 0.0;
    std::array<double, kMaxStateVars> state{};
    uint8_t active_vars = 0;
    uint8_t flags = 0;
};

struct SegmentRecord {
    uint32_t id = 0;
    uint32_t neuron_id = 0;
    float position[3]{};
    float direction[3]{0.0f, 1.0f, 0.0f};
    float length = 0.0f;
    float radius = 0.0f;
    double V_m = -70.0;
    std::array<double, kIonMax> intra_ions{};
    std::array<double, kIonMax> extra_ions{};
    std::array<float, kNtCount> intra_nt{};
    std::array<float, kNtCount> neurotransmitter{};
    std::vector<ModifierRecord> modifiers;
    uint8_t segment_type = SEG_TYPE_SOMA;
    float ATP_level = 5.0f;
    float temperature = 310.15f;
    double I_buffer = 0.0;
    float transcription_signal = 0.0f;
    std::vector<uint32_t> intra_connection_ids;  // <= kMaxIntraPerSegment, each < num_segments
    float ER_Ca2 = 0.4f;
};

struct NeuronRecord {
    uint32_t id = 0;
    uint32_t segment_start = 0;
    uint32_t segment_count = 0;
    uint32_t soma_index = 0;
    float threshold = -50.0f;
    uint8_t type = 0;
};

struct IntraConnectionRecord {
    uint32_t segment_a = 0;
    uint32_t segment_b = 0;
    uint8_t is_intracellular = 1;
};

struct SynapseRecord {
    uint32_t id = 0;
    uint32_t pre_segment = 0;
    uint32_t post_segment = 0;
    uint8_t type = SYNAPSE_TYPE_CHEMICAL;
    float weight = 1.0f;
    float delay = 1.0f;
    float pre_area = 0.0f;
    float post_area = 0.0f;
    std::vector<ModifierRecord> pre_autoreceptors;
    std::vector<ModifierRecord> post_receptors;
    float release_probability = 0.0f;
    float release_amount = 0.0f;
    std::array<float, kNtCount> cleft_neurotransmitter{};
    float facilitation = 0.0f;
    float depression = 0.0f;
    float tau_clearance = 1.0f;
    uint8_t refractory = 0;
    float RRP = 0.0f, RRP_max = 0.0f, RRP_recovery = 0.0f;
    float bouton_Ca = 1e-4f, spine_Ca = 1e-4f, spine_camkii = 0.0f, spine_calcineurin = 0.0f;
};

struct BionDocument {
    uint32_t version = kVersion;
    uint8_t mode = 0;
    uint8_t diffusion_type = 0;
    uint32_t grid_dim[3]{};
    float voxel_size = 0.0f;
    uint64_t timestamp = 0;
    std::vector<NeuronRecord> neurons;
    std::vector<SegmentRecord> segments;
    std::vector<IntraConnectionRecord> connections;
    std::vector<SynapseRecord> synapses;
    uint32_t num_nuclei = 0;  // nuclei are skipped (not used by Stage 1)
};

// Decode a complete in-memory .bion image. On failure `out` is left empty.
Status decode(const uint8_t* data, std::size_t size, BionDocument& out);

// Checks a document against every rule decode() enforces (counts, indices, finiteness, types,
// per-record capacities). encode() refuses any document this rejects.
Status validate(const BionDocument& doc);

// Encode as .bion v14 (nuclei are not written). Nothing is clamped or dropped: a document that
// does not fit the format is rejected with the matching status and `out` is left empty.
Status encode(const BionDocument& doc, std::vector<uint8_t>& out);

const char* statusName(Status s) noexcept;

} // namespace Bion
} // namespace BioCore
