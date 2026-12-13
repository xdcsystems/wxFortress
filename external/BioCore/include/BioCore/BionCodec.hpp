// BioCore - BionCodec.hpp: strict little-endian .bion v14 / v15 binary codec.
//
// v15 = the unchanged v14 image (header version field 15) followed by a trailing extension block
// at the end of the v14 payload (off_nucleus + n_nuclei * sz_nucleus):
//   u32 'BV15' | u32 meta size | BionV15Meta | u64 payload size | payload | u32 crc32c
// where the crc32c (Castagnoli) covers every preceding byte of the file [0, total - 4). The
// payload is the full f64 engine snapshot plus the Stage 2 plasticity / brain state; its layout
// is pinned by kV15SchemaHash (FNV-1a of kV15SchemaDescriptor), which does not depend on the
// dynamic synapse count, so pruning and sprouting never invalidate a save.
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
#include <string>
#include <vector>

#include "BioCore/BioTypes.hpp"

namespace BioCore {
namespace Bion {

inline constexpr uint32_t kMagic          = 0x42494F4Eu;  // bytes on disk: 4E 4F 49 42
inline constexpr uint32_t kVersion        = 14u;          // plain encode() output
inline constexpr uint32_t kVersionV15     = 15u;          // v14 image + trailing extension block
inline constexpr uint32_t kVersionMin     = 10u;          // size-described formats only
inline constexpr uint64_t kMaxFileBytes   = 256ull * 1024ull * 1024ull;

inline constexpr uint64_t kHeaderSize          = 100u;
inline constexpr uint64_t kModifierSize        = 88u;
inline constexpr uint64_t kSegmentSize         = 3216u;
inline constexpr uint64_t kNeuronSize          = 24u;
inline constexpr uint64_t kIntraConnectionSize = 16u;
inline constexpr uint64_t kSynapseSize         = 1568u;
inline constexpr uint64_t kNucleusSize         = 500u;

// v15 trailing extension block.
inline constexpr uint32_t kV15ExtMagic        = 0x35315642u;  // bytes on disk: 42 56 31 35 ("BV15")
inline constexpr uint64_t kV15MetaSize        = 88u;
inline constexpr uint64_t kV15FixedOverhead   = 4u + 4u + kV15MetaSize + 8u + 4u;   // without payload
inline constexpr uint32_t kV15FlagForceSmoothing = 0x1u;

// Layout descriptor of the v15 extension (meta, then the payload sections in order). Any change
// of the payload layout must change this text, and with it kV15SchemaHash.
inline constexpr char kV15SchemaDescriptor[] =
    "bion-v15;meta:u64 schema,u32 active_synapses,u32 max_synapses,f64 sim_time_ms,u64 fast_step_counter,"
    "u64 medium_steps,u64 slow_steps,u64[4] rng,u32 flags,u32 reserved;"
    "payload:u64 engine_bytes,engine-snapshot-v1{u32 magic,u32 version,u32 n_seg,u32 n_mod,u32 n_syn,u32 n_neuron,"
    "f64 dt,f64 t,u64 fast,u64 game,u64 medium,u64 slow,u8 smooth,u64[4] rng,f64[seg] V,f64[seg*7] intra,"
    "f64[seg*7] extra,f64[seg] I_const,f64[7] reservoir,f64[seg] I_buffer,"
    "seg{f64 atp,f64 er_ca,f64 transcription,f64[15] intra_nt,f64[15] nt},"
    "u8[mod] type,u32[mod] synapse,u32[mod] segment,f64[mod] density,f64[mod*8] state,u8[syn] type,u8[syn] nt,"
    "u32[syn] pre,u32[syn] post,f64[syn]x21 weight..release_scale,u8[syn] enabled,u8[syn] was_active,"
    "u32 spine_samples,u32 n_stim{u32,f64,f64,f64,u8},u32 slots{u32 n{u32,f64}},"
    "plasticity{u8 enabled,f64[syn] w_init,f64[syn] w_late,f64[syn] dw_early,f64[syn] ecb_ltd,f64[syn] glu,"
    "u8[syn] flags,u8[syn] weak,u32[n] soma,u32[n] spikes,f64[n] rate,f64[n] target,f64[n] cap,f64[n*n] coact}},"
    "curator-v1{u32 magic,u64 seed,u64 ticks,u64 consolidations,u64 last_slow,u32 n_free_exc,u32[] free_exc,"
    "u32 n_free_inh,u32[] free_inh,u8[24] above,u32[24] kick_left,f64[24] kick_p,u32[24] slow_spikes,f64 da,f64 ht,f64 ne,f64[4] total0,"
    "f64 worst_err,result{u32,f64,f64,f64,u8,u8,u8,f64,u8,f64,f64,f64,f64}}";

constexpr uint64_t fnv1a64(const char* s) noexcept {
    uint64_t h = 0xcbf29ce484222325ull;
    for (; *s != '\0'; ++s) {
        h ^= static_cast<uint8_t>(*s);
        h *= 0x100000001b3ull;
    }
    return h;
}
inline constexpr uint64_t kV15SchemaHash = fnv1a64(kV15SchemaDescriptor);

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

enum class Status : int8_t {   // codes 0 .. -16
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
    BadModifierType = -13,
    BadChecksum = -14,      // v15: crc32c mismatch
    BadSchema = -15,        // v15: struct_schema_hash mismatch
    BadExtension = -16      // v15: malformed extension block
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

// Fixed-size v15 metadata (kV15MetaSize bytes on disk).
struct BionV15Meta {
    uint64_t struct_schema_hash = kV15SchemaHash;
    uint32_t active_synapses = 0;
    uint32_t max_synapses = 0;
    double sim_time_ms = 0.0;
    uint64_t fast_step_counter = 0;
    uint64_t medium_steps = 0;
    uint64_t slow_steps = 0;
    std::array<uint64_t, 4> rng{};   // BioRng s[4]
    uint32_t flags = 0;               // kV15Flag* bits (force_smoothing_)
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
    // v15 only (version == kVersionV15): metadata and the opaque snapshot payload.
    BionV15Meta v15{};
    std::vector<uint8_t> v15_payload;
};

// Decode a complete in-memory .bion image. On failure `out` is left empty.
Status decode(const uint8_t* data, std::size_t size, BionDocument& out);

// Checks a document against every rule decode() enforces (counts, indices, finiteness, types,
// per-record capacities). encode() refuses any document this rejects.
Status validate(const BionDocument& doc);

// Encode as .bion v14 (nuclei are not written). Nothing is clamped or dropped: a document that
// does not fit the format is rejected with the matching status and `out` is left empty.
// A document with version == kVersionV15 is written as the v14 image with header version 15
// followed by the trailing extension block (meta, payload, crc32c).
Status encode(const BionDocument& doc, std::vector<uint8_t>& out);

const char* statusName(Status s) noexcept;

// CRC-32C (Castagnoli, reflected polynomial 0x82F63B78), as used by the v15 trailer.
uint32_t crc32c(const uint8_t* data, std::size_t size) noexcept;

// ---- Files (implemented in BionCodec.cpp with the platform calls) -------------------------------
// Reads a whole file of at most kMaxFileBytes bytes.
bool readFileBytes(const std::string& path, std::vector<uint8_t>& out);
// Atomic replace with backup: write <path>.tmp (fflush, _commit / fsync, fclose); when <path> exists,
// copy it to a durable <path>.bak.tmp and replaceFile() that over <path>.bak (an existing backup is
// never truncated in place; a failed backup aborts the save and leaves <path> and <path>.bak as they
// were); then replaceFile(<path>.tmp, <path>). Temporaries are removed on failure. There is never a
// moment without a valid <path> once one exists.
bool writeFileAtomic(const std::string& path, const std::vector<uint8_t>& bytes);
bool fileExists(const std::string& path);
// Renames `from` to `to`, replacing `to`. Win32: MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH);
// POSIX: rename() and fsync() of the target directory.
bool replaceFile(const std::string& from, const std::string& to);
bool removeFile(const std::string& path);

} // namespace Bion
} // namespace BioCore
