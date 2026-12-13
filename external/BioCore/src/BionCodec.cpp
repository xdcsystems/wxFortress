// BioCore - BionCodec.cpp: strict little-endian .bion v14 / v15 decoder / encoder and the
// atomic file layer.
//
// Layout: header(100) | Neuron[] | Segment[] | IntraConnection[] | Synapse[] | Nucleus[]
//         [ v15: 'BV15' | meta size | BionV15Meta | u64 payload size | payload | crc32c ].
// Element strides come from the header file_sz_* fields (v10+). Nuclei are validated for size
// only and skipped. All size / offset arithmetic is done in uint64_t and checked against the
// real buffer size and kMaxFileBytes before any narrowing to size_t.
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "BioCore/BionCodec.hpp"

namespace BioCore {
namespace Bion {

namespace {

constexpr uint64_t kMaxElementStride = 64ull * 1024ull;

// Minimal byte prefix of each record that this codec reads.
constexpr uint64_t kMinNeuronBytes = NeuronOff::type + 1u;
constexpr uint64_t kMinSegmentBytes = SegmentOff::ER_Ca2 + 4u;
constexpr uint64_t kMinIntraBytes = IntraOff::is_intracellular + 1u;
constexpr uint64_t kMinSynapseBytes = SynapseOff::spine_calcineurin + 4u;

constexpr std::size_t kModifierArrayStride = static_cast<std::size_t>(kModifierSize);

constexpr std::array<uint32_t, 256> makeCrc32cTable() noexcept {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256u; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1u) != 0u ? (c >> 1) ^ 0x82F63B78u : (c >> 1);
        t[i] = c;
    }
    return t;
}
constexpr std::array<uint32_t, 256> kCrc32cTable = makeCrc32cTable();

inline bool fin(float v) noexcept { return std::isfinite(v); }
inline bool fin(double v) noexcept { return std::isfinite(v); }

// Reads one modifier record. Returns Ok or the failure status.
Status readModifier(const uint8_t* p, ModifierRecord& m) noexcept {
    m.type = p[ModifierOff::type];
    if (m.type >= kModTypeCount) return Status::BadModifierType;
    m.density = readF64LE(p + ModifierOff::density);
    if (!fin(m.density)) return Status::NonFinite;
    for (int i = 0; i < kMaxStateVars; ++i) {
        const double v = readF64LE(p + ModifierOff::state + static_cast<std::size_t>(i) * 8u);
        if (!fin(v)) return Status::NonFinite;
        m.state[static_cast<std::size_t>(i)] = v;
    }
    m.active_vars = p[ModifierOff::active_vars];
    if (m.active_vars > static_cast<uint8_t>(kMaxStateVars)) return Status::BadModifierCount;
    m.flags = p[ModifierOff::flags];
    return Status::Ok;
}

Status readModifierList(const uint8_t* base, unsigned count, std::vector<ModifierRecord>& out) {
    out.clear();
    out.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        ModifierRecord m;
        const Status s = readModifier(base + static_cast<std::size_t>(i) * kModifierArrayStride, m);
        if (s != Status::Ok) return s;
        out.push_back(m);
    }
    return Status::Ok;
}

Status readF32Array(const uint8_t* p, float* dst, int n) noexcept {
    for (int i = 0; i < n; ++i) {
        const float v = readF32LE(p + static_cast<std::size_t>(i) * 4u);
        if (!fin(v)) return Status::NonFinite;
        dst[i] = v;
    }
    return Status::Ok;
}

Status readF64Array(const uint8_t* p, double* dst, int n) noexcept {
    for (int i = 0; i < n; ++i) {
        const double v = readF64LE(p + static_cast<std::size_t>(i) * 8u);
        if (!fin(v)) return Status::NonFinite;
        dst[i] = v;
    }
    return Status::Ok;
}

Status readSegment(const uint8_t* p, uint64_t num_segments, SegmentRecord& s) {
    using namespace SegmentOff;
    s.id = readU32LE(p + id);
    s.neuron_id = readU32LE(p + neuron_id);
    Status st = readF32Array(p + position, s.position, 3);
    if (st != Status::Ok) return st;
    st = readF32Array(p + direction, s.direction, 3);
    if (st != Status::Ok) return st;
    s.length = readF32LE(p + length);
    s.radius = readF32LE(p + radius);
    if (!fin(s.length) || !fin(s.radius)) return Status::NonFinite;
    if (!(s.radius > 0.0f) || s.length < 0.0f) return Status::NonFinite;
    s.V_m = readF64LE(p + V_m);
    if (!fin(s.V_m)) return Status::NonFinite;
    st = readF64Array(p + intra_ions, s.intra_ions.data(), kIonMax);
    if (st != Status::Ok) return st;
    st = readF64Array(p + extra_ions, s.extra_ions.data(), kIonMax);
    if (st != Status::Ok) return st;
    st = readF32Array(p + intra_nt, s.intra_nt.data(), kNtCount);
    if (st != Status::Ok) return st;
    st = readF32Array(p + neurotransmitter, s.neurotransmitter.data(), kNtCount);
    if (st != Status::Ok) return st;
    const unsigned mc = p[modifier_count];
    if (mc > static_cast<unsigned>(kMaxModifiersPerSegment)) return Status::BadModifierCount;
    st = readModifierList(p + modifiers, mc, s.modifiers);
    if (st != Status::Ok) return st;
    s.segment_type = p[segment_type];
    s.ATP_level = readF32LE(p + ATP_level);
    s.temperature = readF32LE(p + temperature);
    s.I_buffer = readF64LE(p + I_buffer);
    s.transcription_signal = readF32LE(p + transcription_signal);
    s.ER_Ca2 = readF32LE(p + ER_Ca2);
    if (!fin(s.ATP_level) || !fin(s.temperature) || !fin(s.I_buffer) ||
        !fin(s.transcription_signal) || !fin(s.ER_Ca2)) {
        return Status::NonFinite;
    }
    const unsigned ic = p[intra_connection_count];
    if (ic > static_cast<unsigned>(kMaxIntraPerSegment)) return Status::BadConnection;
    s.intra_connection_ids.clear();
    s.intra_connection_ids.reserve(ic);
    for (unsigned i = 0; i < ic; ++i) {
        const uint32_t cid = readU32LE(p + intra_connection_ids + static_cast<std::size_t>(i) * 4u);
        if (cid >= num_segments) return Status::BadConnection;
        s.intra_connection_ids.push_back(cid);
    }
    return Status::Ok;
}

Status readSynapse(const uint8_t* p, uint64_t num_segments, SynapseRecord& s) {
    using namespace SynapseOff;
    s.id = readU32LE(p + id);
    s.pre_segment = readU32LE(p + pre_segment);
    s.post_segment = readU32LE(p + post_segment);
    s.type = p[type];
    if (s.pre_segment >= num_segments || s.post_segment >= num_segments ||
        s.type >= static_cast<uint8_t>(kSynapseTypeCount)) {
        return Status::BadSynapse;
    }
    const unsigned pre_n = p[pre_autoreceptor_count];
    const unsigned post_n = p[post_receptor_count];
    if (pre_n > static_cast<unsigned>(kMaxPreAutoreceptors) ||
        post_n > static_cast<unsigned>(kMaxPostReceptors)) {
        return Status::BadModifierCount;
    }
    s.weight = readF32LE(p + weight);
    s.delay = readF32LE(p + delay);
    s.pre_area = readF32LE(p + pre_area);
    s.post_area = readF32LE(p + post_area);
    s.release_probability = readF32LE(p + release_probability);
    s.release_amount = readF32LE(p + release_amount);
    s.facilitation = readF32LE(p + facilitation);
    s.depression = readF32LE(p + depression);
    s.tau_clearance = readF32LE(p + tau_clearance);
    s.RRP = readF32LE(p + RRP);
    s.RRP_max = readF32LE(p + RRP_max);
    s.RRP_recovery = readF32LE(p + RRP_recovery);
    s.bouton_Ca = readF32LE(p + bouton_Ca);
    s.spine_Ca = readF32LE(p + spine_Ca);
    s.spine_camkii = readF32LE(p + spine_camkii);
    s.spine_calcineurin = readF32LE(p + spine_calcineurin);
    const float all[] = {s.weight, s.delay, s.pre_area, s.post_area, s.release_probability,
                         s.release_amount, s.facilitation, s.depression, s.tau_clearance, s.RRP,
                         s.RRP_max, s.RRP_recovery, s.bouton_Ca, s.spine_Ca, s.spine_camkii,
                         s.spine_calcineurin};
    for (float v : all) {
        if (!fin(v)) return Status::NonFinite;
    }
    Status st = readF32Array(p + cleft_neurotransmitter, s.cleft_neurotransmitter.data(), kNtCount);
    if (st != Status::Ok) return st;
    s.refractory = p[refractory];
    st = readModifierList(p + pre_autoreceptors, pre_n, s.pre_autoreceptors);
    if (st != Status::Ok) return st;
    return readModifierList(p + post_receptors, post_n, s.post_receptors);
}

void writeModifier(uint8_t* p, const ModifierRecord& m) noexcept {
    p[ModifierOff::type] = m.type;
    writeF64LE(p + ModifierOff::density, m.density);
    for (int i = 0; i < kMaxStateVars; ++i) {
        writeF64LE(p + ModifierOff::state + static_cast<std::size_t>(i) * 8u, m.state[static_cast<std::size_t>(i)]);
    }
    p[ModifierOff::active_vars] = m.active_vars;
    p[ModifierOff::flags] = m.flags;
}

void writeF32Array(uint8_t* p, const float* src, int n) noexcept {
    for (int i = 0; i < n; ++i) writeF32LE(p + static_cast<std::size_t>(i) * 4u, src[i]);
}

void writeF64Array(uint8_t* p, const double* src, int n) noexcept {
    for (int i = 0; i < n; ++i) writeF64LE(p + static_cast<std::size_t>(i) * 8u, src[i]);
}

// Neuron segment range inside [0, num_segments) and soma inside its own range.
bool neuronRangeOk(const NeuronRecord& n, uint64_t num_segments) noexcept {
    const uint64_t begin = n.segment_start;
    const uint64_t end = begin + static_cast<uint64_t>(n.segment_count);
    return end <= num_segments && n.soma_index >= begin && n.soma_index < end &&
           static_cast<uint64_t>(n.soma_index) < num_segments;
}

template <class T, std::size_t N>
bool allFinite(const std::array<T, N>& a) noexcept {
    for (T v : a) {
        if (!fin(v)) return false;
    }
    return true;
}

Status validateModifier(const ModifierRecord& m) noexcept {
    if (m.type >= kModTypeCount) return Status::BadModifierType;
    if (!fin(m.density) || !allFinite(m.state)) return Status::NonFinite;
    if (m.active_vars > static_cast<uint8_t>(kMaxStateVars)) return Status::BadModifierCount;
    return Status::Ok;
}

Status validateModifierList(const std::vector<ModifierRecord>& list, int cap) noexcept {
    if (list.size() > static_cast<std::size_t>(cap)) return Status::BadModifierCount;
    for (const ModifierRecord& m : list) {
        const Status s = validateModifier(m);
        if (s != Status::Ok) return s;
    }
    return Status::Ok;
}

Status validateSegment(const SegmentRecord& s, uint64_t num_segments) noexcept {
    for (int i = 0; i < 3; ++i) {
        if (!fin(s.position[i]) || !fin(s.direction[i])) return Status::NonFinite;
    }
    if (!fin(s.length) || !fin(s.radius) || !(s.radius > 0.0f) || s.length < 0.0f) return Status::NonFinite;
    if (!fin(s.V_m) || !allFinite(s.intra_ions) || !allFinite(s.extra_ions) || !allFinite(s.intra_nt) ||
        !allFinite(s.neurotransmitter)) {
        return Status::NonFinite;
    }
    const Status ms = validateModifierList(s.modifiers, kMaxModifiersPerSegment);
    if (ms != Status::Ok) return ms;
    if (!fin(s.ATP_level) || !fin(s.temperature) || !fin(s.I_buffer) || !fin(s.transcription_signal) ||
        !fin(s.ER_Ca2)) {
        return Status::NonFinite;
    }
    if (s.intra_connection_ids.size() > static_cast<std::size_t>(kMaxIntraPerSegment)) return Status::BadConnection;
    for (uint32_t cid : s.intra_connection_ids) {
        if (cid >= num_segments) return Status::BadConnection;
    }
    return Status::Ok;
}

Status validateSynapse(const SynapseRecord& s, uint64_t num_segments) noexcept {
    if (s.pre_segment >= num_segments || s.post_segment >= num_segments ||
        s.type >= static_cast<uint8_t>(kSynapseTypeCount)) {
        return Status::BadSynapse;
    }
    const float all[] = {s.weight, s.delay, s.pre_area, s.post_area, s.release_probability,
                         s.release_amount, s.facilitation, s.depression, s.tau_clearance, s.RRP,
                         s.RRP_max, s.RRP_recovery, s.bouton_Ca, s.spine_Ca, s.spine_camkii,
                         s.spine_calcineurin};
    for (float v : all) {
        if (!fin(v)) return Status::NonFinite;
    }
    if (!allFinite(s.cleft_neurotransmitter)) return Status::NonFinite;
    const Status a = validateModifierList(s.pre_autoreceptors, kMaxPreAutoreceptors);
    if (a != Status::Ok) return a;
    return validateModifierList(s.post_receptors, kMaxPostReceptors);
}

// v15 metadata: fixed little-endian layout of kV15MetaSize bytes.
void writeV15Meta(uint8_t* p, const BionV15Meta& m) noexcept {
    writeU64LE(p + 0, m.struct_schema_hash);
    writeU32LE(p + 8, m.active_synapses);
    writeU32LE(p + 12, m.max_synapses);
    writeF64LE(p + 16, m.sim_time_ms);
    writeU64LE(p + 24, m.fast_step_counter);
    writeU64LE(p + 32, m.medium_steps);
    writeU64LE(p + 40, m.slow_steps);
    for (std::size_t i = 0; i < 4; ++i) writeU64LE(p + 48 + 8 * i, m.rng[i]);
    writeU32LE(p + 80, m.flags);
    writeU32LE(p + 84, 0u);
}

void readV15Meta(const uint8_t* p, BionV15Meta& m) noexcept {
    m.struct_schema_hash = readU64LE(p + 0);
    m.active_synapses = readU32LE(p + 8);
    m.max_synapses = readU32LE(p + 12);
    m.sim_time_ms = readF64LE(p + 16);
    m.fast_step_counter = readU64LE(p + 24);
    m.medium_steps = readU64LE(p + 32);
    m.slow_steps = readU64LE(p + 40);
    for (std::size_t i = 0; i < 4; ++i) m.rng[i] = readU64LE(p + 48 + 8 * i);
    m.flags = readU32LE(p + 80);
}

Status validateV15(const BionDocument& doc) noexcept {
    const BionV15Meta& m = doc.v15;
    if (m.struct_schema_hash != kV15SchemaHash) return Status::BadSchema;
    if (!fin(m.sim_time_ms) || m.sim_time_ms < 0.0) return Status::NonFinite;
    if (m.active_synapses > m.max_synapses || (m.flags & ~kV15FlagForceSmoothing) != 0u) return Status::BadExtension;
    if (doc.v15_payload.empty()) return Status::BadExtension;
    return Status::Ok;
}

} // namespace

Status decode(const uint8_t* data, std::size_t size, BionDocument& out) {
    out = BionDocument{};
    const uint64_t total_size = static_cast<uint64_t>(size);
    if (data == nullptr || total_size < kHeaderSize) return Status::TooSmall;
    if (total_size > kMaxFileBytes) return Status::TooLarge;

    using namespace HeaderOff;
    if (readU32LE(data + magic) != kMagic) return Status::BadMagic;
    const uint32_t version_in = readU32LE(data + version);
    if (version_in < kVersionMin || version_in > kVersionV15) return Status::BadVersion;

    const uint64_t n_neurons = readU32LE(data + num_neurons);
    const uint64_t n_segments = readU32LE(data + num_segments);
    const uint64_t n_intra = readU32LE(data + num_intra_connections);
    const uint64_t n_synapses = readU32LE(data + num_synapses);
    const uint64_t n_nuclei = readU32LE(data + HeaderOff::num_nuclei);
    if (n_segments == 0) return Status::ZeroSegments;

    const uint64_t sz_segment = readU32LE(data + file_sz_segment);
    const uint64_t sz_synapse = readU32LE(data + file_sz_synapse);
    const uint64_t sz_nucleus = readU32LE(data + file_sz_nucleus);
    const uint64_t sz_intra = readU32LE(data + file_sz_intraconnection);
    const uint64_t sz_neuron = readU32LE(data + file_sz_neuron);
    const uint64_t sz_modifier = readU32LE(data + file_sz_modifier);
    if (sz_modifier != kModifierSize) return Status::BadRecordSize;
    if (sz_segment < kMinSegmentBytes || sz_segment > kMaxElementStride ||
        sz_synapse < kMinSynapseBytes || sz_synapse > kMaxElementStride ||
        sz_intra < kMinIntraBytes || sz_intra > kMaxElementStride ||
        sz_neuron < kMinNeuronBytes || sz_neuron > kMaxElementStride ||
        sz_nucleus > kMaxElementStride || (n_nuclei > 0 && sz_nucleus == 0)) {
        return Status::BadRecordSize;
    }

    // Every term is < 2^32 * 2^16 = 2^48; the sum of five cannot overflow uint64_t.
    const uint64_t off_neuron = kHeaderSize;
    const uint64_t off_segment = off_neuron + n_neurons * sz_neuron;
    const uint64_t off_intra = off_segment + n_segments * sz_segment;
    const uint64_t off_synapse = off_intra + n_intra * sz_intra;
    const uint64_t off_nucleus = off_synapse + n_synapses * sz_synapse;
    const uint64_t required = off_nucleus + n_nuclei * sz_nucleus;
    if (required > kMaxFileBytes) return Status::TooLarge;
    if (required > total_size) return Status::Truncated;

    // v15: the extension block must follow the v14 payload exactly and fill the rest of the file.
    // A version-15 header without its block is not a valid v15 image (BadVersion).
    BionV15Meta meta{};
    uint64_t payload_off = 0, payload_size = 0;
    if (version_in == kVersionV15) {
        const uint64_t rest = total_size - required;
        if (rest < kV15FixedOverhead) return Status::BadVersion;
        const uint8_t* x = data + static_cast<std::size_t>(required);
        if (readU32LE(x) != kV15ExtMagic || readU32LE(x + 4) != kV15MetaSize) return Status::BadExtension;
        payload_size = readU64LE(x + 8 + kV15MetaSize);
        if (payload_size == 0 || payload_size > rest - kV15FixedOverhead) return Status::Truncated;
        if (payload_size != rest - kV15FixedOverhead) return Status::BadExtension;
        const uint32_t stored = readU32LE(data + static_cast<std::size_t>(total_size - 4u));
        if (crc32c(data, static_cast<std::size_t>(total_size - 4u)) != stored) return Status::BadChecksum;
        readV15Meta(x + 8, meta);
        payload_off = required + 8u + kV15MetaSize + 8u;
    }

    BionDocument doc;
    doc.version = version_in;
    doc.mode = data[mode];
    doc.diffusion_type = data[diffusion_type];
    doc.grid_dim[0] = readU32LE(data + grid_dim_x);
    doc.grid_dim[1] = readU32LE(data + grid_dim_y);
    doc.grid_dim[2] = readU32LE(data + grid_dim_z);
    doc.voxel_size = readF32LE(data + voxel_size);
    if (!fin(doc.voxel_size)) return Status::NonFinite;
    doc.timestamp = readU64LE(data + timestamp);
    doc.num_nuclei = static_cast<uint32_t>(n_nuclei);

    // Past this point every count is bounded by the real buffer size (<= 256 MiB).
    doc.neurons.reserve(static_cast<std::size_t>(n_neurons));
    for (uint64_t i = 0; i < n_neurons; ++i) {
        const uint8_t* p = data + static_cast<std::size_t>(off_neuron + i * sz_neuron);
        NeuronRecord n;
        n.id = readU32LE(p + NeuronOff::id);
        n.segment_start = readU32LE(p + NeuronOff::segment_start);
        n.segment_count = readU32LE(p + NeuronOff::segment_count);
        n.soma_index = readU32LE(p + NeuronOff::soma_index);
        n.threshold = readF32LE(p + NeuronOff::threshold);
        n.type = p[NeuronOff::type];
        if (!neuronRangeOk(n, n_segments)) return Status::BadNeuron;
        if (!fin(n.threshold)) return Status::NonFinite;
        doc.neurons.push_back(n);
    }

    doc.segments.reserve(static_cast<std::size_t>(n_segments));
    for (uint64_t i = 0; i < n_segments; ++i) {
        const uint8_t* p = data + static_cast<std::size_t>(off_segment + i * sz_segment);
        SegmentRecord s;
        const Status st = readSegment(p, n_segments, s);
        if (st != Status::Ok) return st;
        doc.segments.push_back(std::move(s));
    }

    doc.connections.reserve(static_cast<std::size_t>(n_intra));
    for (uint64_t i = 0; i < n_intra; ++i) {
        const uint8_t* p = data + static_cast<std::size_t>(off_intra + i * sz_intra);
        IntraConnectionRecord c;
        c.segment_a = readU32LE(p + IntraOff::segment_a);
        c.segment_b = readU32LE(p + IntraOff::segment_b);
        c.is_intracellular = p[IntraOff::is_intracellular];
        if (c.segment_a >= n_segments || c.segment_b >= n_segments) return Status::BadConnection;
        doc.connections.push_back(c);
    }

    doc.synapses.reserve(static_cast<std::size_t>(n_synapses));
    for (uint64_t i = 0; i < n_synapses; ++i) {
        const uint8_t* p = data + static_cast<std::size_t>(off_synapse + i * sz_synapse);
        SynapseRecord s;
        const Status st = readSynapse(p, n_segments, s);
        if (st != Status::Ok) return st;
        doc.synapses.push_back(std::move(s));
    }

    if (version_in == kVersionV15) {
        doc.v15 = meta;
        const uint8_t* pb = data + static_cast<std::size_t>(payload_off);
        doc.v15_payload.assign(pb, pb + static_cast<std::size_t>(payload_size));
        const Status vs = validateV15(doc);
        if (vs != Status::Ok) return vs;
    }

    out = std::move(doc);
    return Status::Ok;
}

Status validate(const BionDocument& doc) {
    const uint64_t n_neurons = doc.neurons.size();
    const uint64_t n_segments = doc.segments.size();
    const uint64_t n_intra = doc.connections.size();
    const uint64_t n_synapses = doc.synapses.size();
    const uint64_t u32max = 0xFFFFFFFFull;
    if (n_neurons > u32max || n_segments > u32max || n_intra > u32max || n_synapses > u32max) {
        return Status::TooLarge;
    }
    // Per-term bound 2^32 * 2^12 keeps the sum far from overflow.
    const bool v15 = doc.version == kVersionV15;
    const uint64_t ext = v15 ? kV15FixedOverhead + static_cast<uint64_t>(doc.v15_payload.size()) : 0u;
    const uint64_t total = kHeaderSize + n_neurons * kNeuronSize + n_segments * kSegmentSize +
                           n_intra * kIntraConnectionSize + n_synapses * kSynapseSize + ext;
    if (total > kMaxFileBytes) return Status::TooLarge;
    if (doc.version < kVersionMin || doc.version > kVersionV15) return Status::BadVersion;
    if (v15) {
        const Status vs = validateV15(doc);
        if (vs != Status::Ok) return vs;
    }
    if (n_segments == 0) return Status::ZeroSegments;
    if (!fin(doc.voxel_size)) return Status::NonFinite;
    for (const NeuronRecord& n : doc.neurons) {
        if (!neuronRangeOk(n, n_segments)) return Status::BadNeuron;
        if (!fin(n.threshold)) return Status::NonFinite;
    }
    for (const SegmentRecord& s : doc.segments) {
        const Status st = validateSegment(s, n_segments);
        if (st != Status::Ok) return st;
    }
    for (const IntraConnectionRecord& c : doc.connections) {
        if (c.segment_a >= n_segments || c.segment_b >= n_segments) return Status::BadConnection;
    }
    for (const SynapseRecord& s : doc.synapses) {
        const Status st = validateSynapse(s, n_segments);
        if (st != Status::Ok) return st;
    }
    return Status::Ok;
}

Status encode(const BionDocument& doc, std::vector<uint8_t>& out) {
    out.clear();
    const Status valid = validate(doc);
    if (valid != Status::Ok) return valid;
    const uint64_t n_neurons = doc.neurons.size();
    const uint64_t n_segments = doc.segments.size();
    const uint64_t n_intra = doc.connections.size();
    const uint64_t n_synapses = doc.synapses.size();
    const uint64_t off_segment = kHeaderSize + n_neurons * kNeuronSize;
    const uint64_t off_intra = off_segment + n_segments * kSegmentSize;
    const uint64_t off_synapse = off_intra + n_intra * kIntraConnectionSize;
    const uint64_t body = off_synapse + n_synapses * kSynapseSize;
    const bool v15 = doc.version == kVersionV15;
    const uint64_t total = body + (v15 ? kV15FixedOverhead + static_cast<uint64_t>(doc.v15_payload.size()) : 0u);

    std::vector<uint8_t> buf(static_cast<std::size_t>(total), 0u);
    uint8_t* b = buf.data();

    using namespace HeaderOff;
    writeU32LE(b + magic, kMagic);
    writeU32LE(b + version, v15 ? kVersionV15 : kVersion);
    b[mode] = doc.mode;
    b[diffusion_type] = doc.diffusion_type;
    writeU32LE(b + num_neurons, static_cast<uint32_t>(n_neurons));
    writeU32LE(b + num_segments, static_cast<uint32_t>(n_segments));
    writeU32LE(b + num_intra_connections, static_cast<uint32_t>(n_intra));
    writeU32LE(b + num_synapses, static_cast<uint32_t>(n_synapses));
    writeU32LE(b + grid_dim_x, doc.grid_dim[0]);
    writeU32LE(b + grid_dim_y, doc.grid_dim[1]);
    writeU32LE(b + grid_dim_z, doc.grid_dim[2]);
    writeF32LE(b + voxel_size, doc.voxel_size);
    writeU64LE(b + timestamp, doc.timestamp);
    {
        static constexpr char kBuildId[] = "BioCore";
        for (std::size_t i = 0; i + 1 < sizeof(kBuildId); ++i) b[build_id + i] = static_cast<uint8_t>(kBuildId[i]);
    }
    writeU32LE(b + HeaderOff::num_nuclei, 0u);
    writeU32LE(b + nucleus_version, 0u);
    writeU32LE(b + file_sz_segment, static_cast<uint32_t>(kSegmentSize));
    writeU32LE(b + file_sz_synapse, static_cast<uint32_t>(kSynapseSize));
    writeU32LE(b + file_sz_nucleus, static_cast<uint32_t>(kNucleusSize));
    writeU32LE(b + file_sz_intraconnection, static_cast<uint32_t>(kIntraConnectionSize));
    writeU32LE(b + file_sz_neuron, static_cast<uint32_t>(kNeuronSize));
    writeU32LE(b + file_sz_modifier, static_cast<uint32_t>(kModifierSize));

    for (std::size_t i = 0; i < doc.neurons.size(); ++i) {
        uint8_t* p = b + static_cast<std::size_t>(kHeaderSize + i * kNeuronSize);
        const NeuronRecord& n = doc.neurons[i];
        writeU32LE(p + NeuronOff::id, n.id);
        writeU32LE(p + NeuronOff::segment_start, n.segment_start);
        writeU32LE(p + NeuronOff::segment_count, n.segment_count);
        writeU32LE(p + NeuronOff::soma_index, n.soma_index);
        writeF32LE(p + NeuronOff::threshold, n.threshold);
        p[NeuronOff::type] = n.type;
    }

    for (std::size_t i = 0; i < doc.segments.size(); ++i) {
        using namespace SegmentOff;
        uint8_t* p = b + static_cast<std::size_t>(off_segment + i * kSegmentSize);
        const SegmentRecord& s = doc.segments[i];
        writeU32LE(p + id, s.id);
        writeU32LE(p + neuron_id, s.neuron_id);
        writeF32Array(p + position, s.position, 3);
        writeF32Array(p + direction, s.direction, 3);
        writeF32LE(p + length, s.length);
        writeF32LE(p + radius, s.radius);
        writeF64LE(p + V_m, s.V_m);
        writeF64Array(p + intra_ions, s.intra_ions.data(), kIonMax);
        writeF64Array(p + extra_ions, s.extra_ions.data(), kIonMax);
        writeF32Array(p + intra_nt, s.intra_nt.data(), kNtCount);
        writeF32Array(p + neurotransmitter, s.neurotransmitter.data(), kNtCount);
        const std::size_t mc = s.modifiers.size();   // <= kMaxModifiersPerSegment (validated)
        for (std::size_t k = 0; k < mc; ++k) {
            writeModifier(p + modifiers + k * kModifierArrayStride, s.modifiers[k]);
        }
        p[modifier_count] = static_cast<uint8_t>(mc);
        p[segment_type] = s.segment_type;
        writeF32LE(p + ATP_level, s.ATP_level);
        writeF32LE(p + temperature, s.temperature);
        writeF64LE(p + I_buffer, s.I_buffer);
        writeF32LE(p + transcription_signal, s.transcription_signal);
        for (std::size_t k = 0; k < s.intra_connection_ids.size(); ++k) {
            writeU32LE(p + intra_connection_ids + k * 4u, s.intra_connection_ids[k]);
        }
        p[intra_connection_count] = static_cast<uint8_t>(s.intra_connection_ids.size());
        writeF32LE(p + ER_Ca2, s.ER_Ca2);
    }

    for (std::size_t i = 0; i < doc.connections.size(); ++i) {
        uint8_t* p = b + static_cast<std::size_t>(off_intra + i * kIntraConnectionSize);
        const IntraConnectionRecord& c = doc.connections[i];
        writeU32LE(p + IntraOff::segment_a, c.segment_a);
        writeU32LE(p + IntraOff::segment_b, c.segment_b);
        p[IntraOff::is_intracellular] = c.is_intracellular;
    }

    for (std::size_t i = 0; i < doc.synapses.size(); ++i) {
        using namespace SynapseOff;
        uint8_t* p = b + static_cast<std::size_t>(off_synapse + i * kSynapseSize);
        const SynapseRecord& s = doc.synapses[i];
        writeU32LE(p + id, s.id);
        writeU32LE(p + pre_segment, s.pre_segment);
        writeU32LE(p + post_segment, s.post_segment);
        p[type] = s.type;
        writeF32LE(p + weight, s.weight);
        writeF32LE(p + delay, s.delay);
        writeF32LE(p + pre_area, s.pre_area);
        writeF32LE(p + post_area, s.post_area);
        const std::size_t pre_n = s.pre_autoreceptors.size();   // validated <= cap
        for (std::size_t k = 0; k < pre_n; ++k) {
            writeModifier(p + pre_autoreceptors + k * kModifierArrayStride, s.pre_autoreceptors[k]);
        }
        p[pre_autoreceptor_count] = static_cast<uint8_t>(pre_n);
        const std::size_t post_n = s.post_receptors.size();     // validated <= cap
        for (std::size_t k = 0; k < post_n; ++k) {
            writeModifier(p + post_receptors + k * kModifierArrayStride, s.post_receptors[k]);
        }
        p[post_receptor_count] = static_cast<uint8_t>(post_n);
        writeF32LE(p + release_probability, s.release_probability);
        writeF32LE(p + release_amount, s.release_amount);
        writeF32Array(p + cleft_neurotransmitter, s.cleft_neurotransmitter.data(), kNtCount);
        writeF32LE(p + facilitation, s.facilitation);
        writeF32LE(p + depression, s.depression);
        writeF32LE(p + tau_clearance, s.tau_clearance);
        p[refractory] = s.refractory;
        writeF32LE(p + RRP, s.RRP);
        writeF32LE(p + RRP_max, s.RRP_max);
        writeF32LE(p + RRP_recovery, s.RRP_recovery);
        writeF32LE(p + bouton_Ca, s.bouton_Ca);
        writeF32LE(p + spine_Ca, s.spine_Ca);
        writeF32LE(p + spine_camkii, s.spine_camkii);
        writeF32LE(p + spine_calcineurin, s.spine_calcineurin);
    }
    if (v15) {
        uint8_t* x = b + static_cast<std::size_t>(body);
        writeU32LE(x, kV15ExtMagic);
        writeU32LE(x + 4, static_cast<uint32_t>(kV15MetaSize));
        writeV15Meta(x + 8, doc.v15);
        writeU64LE(x + 8 + kV15MetaSize, static_cast<uint64_t>(doc.v15_payload.size()));
        uint8_t* pl = x + 8 + kV15MetaSize + 8;
        for (std::size_t i = 0; i < doc.v15_payload.size(); ++i) pl[i] = doc.v15_payload[i];
        const std::size_t crc_at = static_cast<std::size_t>(total - 4u);
        writeU32LE(b + crc_at, crc32c(b, crc_at));
    }
    out = std::move(buf);
    return Status::Ok;
}

uint32_t crc32c(const uint8_t* data, std::size_t size) noexcept {
    uint32_t c = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < size; ++i) c = kCrc32cTable[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

const char* statusName(Status s) noexcept {
    switch (s) {
        case Status::Ok: return "Ok";
        case Status::TooSmall: return "TooSmall";
        case Status::TooLarge: return "TooLarge";
        case Status::BadMagic: return "BadMagic";
        case Status::BadVersion: return "BadVersion";
        case Status::ZeroSegments: return "ZeroSegments";
        case Status::BadRecordSize: return "BadRecordSize";
        case Status::Truncated: return "Truncated";
        case Status::BadConnection: return "BadConnection";
        case Status::BadSynapse: return "BadSynapse";
        case Status::BadNeuron: return "BadNeuron";
        case Status::BadModifierCount: return "BadModifierCount";
        case Status::NonFinite: return "NonFinite";
        case Status::BadModifierType: return "BadModifierType";
        case Status::BadChecksum: return "BadChecksum";
        case Status::BadSchema: return "BadSchema";
        case Status::BadExtension: return "BadExtension";
    }
    return "Unknown";
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
namespace {

constexpr std::size_t kReadChunk = 64u * 1024u;

#ifdef _WIN32
std::wstring widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

FILE* openFile(const std::string& path, bool write) {
    const std::wstring w = widen(path);
    if (w.empty()) return nullptr;
    return _wfopen(w.c_str(), write ? L"wb" : L"rb");
}

// Flushes the C stream and commits the OS buffers to the disk.
bool syncFile(FILE* fp) { return std::fflush(fp) == 0 && _commit(_fileno(fp)) == 0; }
#else
FILE* openFile(const std::string& path, bool write) { return std::fopen(path.c_str(), write ? "wb" : "rb"); }

bool syncFile(FILE* fp) { return std::fflush(fp) == 0 && fsync(fileno(fp)) == 0; }

// fsync() of the directory holding `path`, so the rename itself is durable.
void syncParentDirectory(const std::string& path) {
    const std::size_t slash = path.find_last_of('/');
    const std::string dir = slash == std::string::npos ? std::string(".") : (slash == 0 ? std::string("/") : path.substr(0, slash));
    const int fd = open(dir.c_str(), O_RDONLY);
    if (fd < 0) return;
    (void)fsync(fd);
    (void)close(fd);
}
#endif

// Writes all bytes to a new file and makes them durable before the stream is closed.
bool writeDurable(const std::string& path, const uint8_t* data, std::size_t size) {
    FILE* fp = openFile(path, true);
    if (fp == nullptr) return false;
    bool ok = size == 0 || std::fwrite(data, 1, size, fp) == size;
    ok = syncFile(fp) && ok;
    ok = std::fclose(fp) == 0 && ok;
    return ok;
}

} // namespace

bool readFileBytes(const std::string& path, std::vector<uint8_t>& out) {
    out.clear();
    FILE* fp = openFile(path, false);
    if (fp == nullptr) return false;
    bool ok = true;
    std::array<uint8_t, kReadChunk> chunk{};
    for (;;) {
        const std::size_t got = std::fread(chunk.data(), 1, chunk.size(), fp);
        if (got > 0) {
            if (static_cast<uint64_t>(out.size()) + got > kMaxFileBytes) {
                ok = false;
                break;
            }
            out.insert(out.end(), chunk.data(), chunk.data() + got);
        }
        if (got < chunk.size()) {
            ok = std::ferror(fp) == 0;
            break;
        }
    }
    (void)std::fclose(fp);
    if (!ok) out.clear();
    return ok;
}

bool fileExists(const std::string& path) {
#ifdef _WIN32
    const std::wstring w = widen(path);
    if (w.empty()) return false;
    const DWORD attr = GetFileAttributesW(w.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
#endif
}

bool replaceFile(const std::string& from, const std::string& to) {
#ifdef _WIN32
    const std::wstring wf = widen(from), wt = widen(to);
    if (wf.empty() || wt.empty()) return false;
    return MoveFileExW(wf.c_str(), wt.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    const bool renamed = std::rename(from.c_str(), to.c_str()) == 0;
    if (renamed) syncParentDirectory(to);
    return renamed;
#endif
}

bool removeFile(const std::string& path) {
#ifdef _WIN32
    const std::wstring w = widen(path);
    return !w.empty() && DeleteFileW(w.c_str()) != 0;
#else
    return std::remove(path.c_str()) == 0;
#endif
}

bool writeFileAtomic(const std::string& path, const std::vector<uint8_t>& bytes) {
    if (path.empty() || bytes.size() > kMaxFileBytes) return false;
    const std::string tmp = path + ".tmp";
    const std::string bak = path + ".bak";
    // 1. <path>.tmp, flushed and committed before it is closed (never rename an open file).
    if (!writeDurable(tmp, bytes.data(), bytes.size())) {
        (void)removeFile(tmp);
        return false;
    }
#ifdef _WIN32
    const std::wstring wpath = widen(path), wtmp = widen(tmp), wbak = widen(bak);
    if (wpath.empty() || wtmp.empty() || wbak.empty()) return false;
    // 2. The previous file stays in place while it is copied to <path>.bak.
    if (fileExists(path)) (void)CopyFileW(wpath.c_str(), wbak.c_str(), FALSE);
    // 3. Atomic replace.
    if (MoveFileExW(wtmp.c_str(), wpath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
        (void)removeFile(tmp);
        return false;
    }
    return true;
#else
    // 2. Durable copy of the previous file as <path>.bak (the main file is never absent).
    const bool had_previous = fileExists(path);
    if (had_previous) {
        std::vector<uint8_t> prev;
        if (readFileBytes(path, prev)) (void)writeDurable(bak, prev.data(), prev.size());
    }
    // 3. Atomic replace, then make the directory entry durable.
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        (void)removeFile(tmp);
        return false;
    }
    syncParentDirectory(path);
    return true;
#endif
}

} // namespace Bion
} // namespace BioCore
