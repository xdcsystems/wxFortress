// BioCore - BionCodec.cpp: strict little-endian .bion v14 decoder / encoder.
//
// Layout: header(100) | Neuron[] | Segment[] | IntraConnection[] | Synapse[] | Nucleus[].
// Element strides come from the header file_sz_* fields (v10+). Nuclei are validated for size
// only and skipped. All size / offset arithmetic is done in uint64_t and checked against the
// real buffer size and kMaxFileBytes before any narrowing to size_t.
#include "BioCore/BionCodec.hpp"

#include <cmath>
#include <utility>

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

} // namespace

Status decode(const uint8_t* data, std::size_t size, BionDocument& out) {
    out = BionDocument{};
    const uint64_t total_size = static_cast<uint64_t>(size);
    if (data == nullptr || total_size < kHeaderSize) return Status::TooSmall;
    if (total_size > kMaxFileBytes) return Status::TooLarge;

    using namespace HeaderOff;
    if (readU32LE(data + magic) != kMagic) return Status::BadMagic;
    const uint32_t version_in = readU32LE(data + version);
    if (version_in < kVersionMin || version_in > kVersion) return Status::BadVersion;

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
    const uint64_t total = kHeaderSize + n_neurons * kNeuronSize + n_segments * kSegmentSize +
                           n_intra * kIntraConnectionSize + n_synapses * kSynapseSize;
    if (total > kMaxFileBytes) return Status::TooLarge;
    if (doc.version < kVersionMin || doc.version > kVersion) return Status::BadVersion;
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
    const uint64_t total = off_synapse + n_synapses * kSynapseSize;

    std::vector<uint8_t> buf(static_cast<std::size_t>(total), 0u);
    uint8_t* b = buf.data();

    using namespace HeaderOff;
    writeU32LE(b + magic, kMagic);
    writeU32LE(b + version, kVersion);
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
    out = std::move(buf);
    return Status::Ok;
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
    }
    return "Unknown";
}

} // namespace Bion
} // namespace BioCore
