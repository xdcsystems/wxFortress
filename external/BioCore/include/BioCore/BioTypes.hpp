// BioCore - BioTypes.hpp: identifiers (ModType / IonType / NtType / GeneType),
// 64-byte aligned buffers and the Hot/Cold CSR structure-of-arrays engine layout.
//
// Numeric identifiers match the .bion v14 wire format so that files remain portable.
//
// Stage 2 additions keep the Stage 1 behaviour bit-identical by default: release_scale = 1.0
// and syn_enabled = 1 on every synapse, and PlasticitySoA (slow-tier plasticity, homeostasis
// and structural state, kept apart from the fast electrophysiology arrays) is disabled.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

#include "BioCore/BioUnits.hpp"

namespace BioCore {

inline constexpr uint32_t kInvalidIndex = 0xFFFFFFFFu;

// ---------------------------------------------------------------------------
// Ions
// ---------------------------------------------------------------------------
enum IonType : uint8_t {
    ION_NA = 0,
    ION_K  = 1,
    ION_CA = 2,
    ION_CL = 3,
    ION_MG = 4,
    ION_A  = 5,   // immobile intracellular macro-anion, z = -1, D = 0
    ION_H  = 6
};
inline constexpr int kIonCount = 7;   // active species
inline constexpr int kIonMax   = 8;   // wire-format slots

inline constexpr std::array<int, kIonCount> kIonValence = {+1, +1, +2, -1, +2, -1, +1};
// Intracellular diffusion coefficients (um^2/ms), 37 C.
inline constexpr std::array<double, kIonCount> kIonDiffusion = {1.33, 1.96, 0.22, 2.03, 0.10, 0.0, 9.31};

inline constexpr std::array<double, kIonCount> kRestIntra = {
    kRestIntraNa, kRestIntraK, kRestIntraCa, kRestIntraCl, kRestIntraMg, kRestIntraA, kRestIntraH};
inline constexpr std::array<double, kIonCount> kRestExtra = {
    kRestExtraNa, kRestExtraK, kRestExtraCa, kRestExtraCl, kRestExtraMg, kRestExtraA, kRestExtraH};

// ---------------------------------------------------------------------------
// Neurotransmitters
// ---------------------------------------------------------------------------
enum NtType : uint8_t {
    NT_GLUTAMATE = 0, NT_GABA = 1, NT_DOPAMINE = 2, NT_SEROTONIN = 3, NT_ACETYLCHOLINE = 4,
    NT_ADENOSINE = 5, NT_NORADRENALINE = 6, NT_GLYCINE = 7, NT_HISTAMINE = 8,
    NT_ENDOCANNABINOID = 9, NT_ATP = 10, NT_MELATONIN = 11, NT_MAGNESIUM = 12,
    NT_NICOTINE = 13, NT_CAPSAICIN = 14
};
inline constexpr int kNtCount = 15;

// Molecular masses (Da) for Stokes-Einstein scaling D ~ M^(-1/3).
// Defect #14: index 14 (capsaicin) was missing upstream (silently 0).
inline constexpr std::array<double, kNtCount> kNtMolecularMass = {
    147.0, 103.0, 153.0, 176.0, 146.0, 267.0, 169.0, 75.0,
    111.0, 348.0, 507.0, 232.0, 24.0, 162.0, 305.4};

// ---------------------------------------------------------------------------
// Genes (nucleus)
// ---------------------------------------------------------------------------
enum GeneType : uint8_t {
    GENE_CREB = 0, GENE_CFOS = 1, GENE_ZIF268 = 2, GENE_ARC = 3, GENE_BDNF = 4,
    GENE_COFILIN = 5, GENE_MMP9 = 6, GENE_TIMP = 7, GENE_GLUR1 = 8, GENE_GLUR2 = 9,
    GENE_PSD95 = 10, GENE_NEUREXIN = 11, GENE_NEUROLIGIN = 12, GENE_DYNAMIN = 13,
    GENE_CLATHRIN = 14, GENE_INTEGRINB3 = 15, GENE_TRKB = 16, GENE_MTOR = 17,
    GENE_S6K1 = 18, GENE_4EBP = 19,
    GENE_TF_LHX3 = 20, GENE_TF_ISLET1 = 21, GENE_TF_PAX2 = 22, GENE_TF_BRN3A = 23,
    GENE_TF_MNX1 = 24, GENE_TF_LMX1B = 25,
    GENE_SCN1A = 26, GENE_KCND2 = 27, GENE_KCNQ2 = 28, GENE_KCNQ3 = 29, GENE_CACNA1G = 30,
    GENE_HCN1 = 31, GENE_HCN2 = 32, GENE_KCNJ2 = 33, GENE_KCNK2 = 34, GENE_KCNMA1 = 35,
    GENE_SYN1 = 36, GENE_VAMP2 = 37, GENE_SNAP25 = 38, GENE_STX1A = 39, GENE_SYT1 = 40,
    GENE_SYT7 = 41, GENE_UNC13A = 42, GENE_RIMS1 = 43, GENE_CPLX1 = 44, GENE_KCNT1 = 45,
    GENE_CACNA1H = 46, GENE_KCND3 = 47, GENE_KCNC2 = 48, GENE_KCNC3 = 49, GENE_KCNB2 = 50,
    GENE_KCNA4 = 51, GENE_KCNA6 = 52, GENE_KCNJ12 = 53, GENE_KCNN4 = 54, GENE_TRPC3 = 55,
    GENE_TRPM7 = 56
};
inline constexpr int kGeneCount = 57;

// ---------------------------------------------------------------------------
// Modifier (mechanism) types. Only IDs used by BioCore are named; any value
// below kModTypeCount is accepted by the codec.
// ---------------------------------------------------------------------------
enum ModType : uint8_t {
    MOD_CAV13                  = 1,
    MOD_IONOTROPIC_CL          = 2,
    MOD_PUMP_NAK               = 7,
    MOD_NT_RECEPTOR_AMPA       = 8,
    MOD_NT_RECEPTOR_NMDA       = 9,
    MOD_NT_RECEPTOR_GABAA      = 11,
    MOD_NT_RECEPTOR_5HT1A      = 18,
    MOD_NT_RECEPTOR_D2         = 22,
    MOD_NT_RECEPTOR_CB1        = 36,
    MOD_NT_RECEPTOR_D1         = 44,
    MOD_NT_RECEPTOR_A2A        = 46,
    MOD_NT_RECEPTOR_5HT2A      = 52,
    MOD_NT_RECEPTOR_MGLUR5     = 61,
    MOD_NB_SOMA_ATP            = 77,
    MOD_NB_CREB_TRANSCRIPTION  = 79,
    MOD_CAMKII                 = 82,
    MOD_CALCINEURIN            = 83,
    MOD_CA_L_TYPE              = 84,
    MOD_KV42                   = 85,
    MOD_ECB_SYNTHESIS          = 86,
    MOD_PIR_TTYPE_CALCIUM      = 96,
    MOD_PMCA                   = 98,
    MOD_NCX                    = 99,
    MOD_KCC2                   = 100,
    MOD_CA_LEAK                = 101,
    MOD_CA_BUFFER              = 102,
    MOD_SK_CHANNEL             = 103,
    MOD_BK_CHANNEL             = 104,
    MOD_KIR_CHANNEL            = 106,
    MOD_K2P_LEAK               = 107,
    MOD_KV7_MCURRENT           = 112,
    MOD_PP1_INHIBITOR_DARPP32  = 113,
    MOD_CONNEXIN_CX36          = 114,
    MOD_KNA_KCNT1              = 121,
    MOD_SERCA                  = 126,
    MOD_HCN2                   = 130,
    MOD_NALCN                  = 133,
    MOD_CAMP_PKA               = 135,
    MOD_PLC_IP3_DAG            = 136,
    MOD_PKC                    = 137,
    MOD_CAV21                  = 140,
    MOD_AXON_NAV16             = 141,
    MOD_AXON_NAV12             = 142,
    MOD_KV31                   = 150,
    MOD_KV11                   = 156,
    MOD_PIEZO2                 = 189,
    MOD_NT_RECEPTOR_NMDA_2B    = 194,
    MOD_KV21                   = 196,
    MOD_PUMP_NAK_A3            = 197,
    MOD_NAV11                  = 199,
    MOD_CAV31                  = 200
};
inline constexpr int kModTypeCount  = 212;
inline constexpr int kModTableSize  = 256;
inline constexpr int kMaxStateVars  = 8;

// The 48 Stage 1 mechanisms.
inline constexpr std::array<uint8_t, 48> kStage1Mechanisms = {
    // Excitability and repolarisation (18)
    MOD_AXON_NAV16, MOD_AXON_NAV12, MOD_NAV11, MOD_KV11, MOD_KV21, MOD_KV31, MOD_KV42,
    MOD_KV7_MCURRENT, MOD_SK_CHANNEL, MOD_BK_CHANNEL, MOD_KIR_CHANNEL, MOD_KNA_KCNT1,
    MOD_HCN2, MOD_CAV13, MOD_CA_L_TYPE, MOD_CAV21, MOD_CAV31, MOD_PIEZO2,
    // Rest, ion and energy homeostasis (12)
    MOD_K2P_LEAK, MOD_NALCN, MOD_CA_LEAK, MOD_IONOTROPIC_CL, MOD_PUMP_NAK, MOD_PUMP_NAK_A3,
    MOD_PMCA, MOD_NCX, MOD_KCC2, MOD_CA_BUFFER, MOD_SERCA, MOD_NB_SOMA_ATP,
    // Synaptic, neuromodulatory and plasticity signalling (18)
    MOD_NT_RECEPTOR_AMPA, MOD_NT_RECEPTOR_NMDA, MOD_NT_RECEPTOR_NMDA_2B, MOD_NT_RECEPTOR_GABAA,
    MOD_NT_RECEPTOR_D1, MOD_NT_RECEPTOR_D2, MOD_NT_RECEPTOR_5HT1A, MOD_NT_RECEPTOR_5HT2A,
    MOD_NT_RECEPTOR_A2A, MOD_NT_RECEPTOR_MGLUR5, MOD_NT_RECEPTOR_CB1, MOD_CAMP_PKA,
    MOD_PLC_IP3_DAG, MOD_PKC, MOD_PP1_INHIBITOR_DARPP32, MOD_ECB_SYNTHESIS,
    MOD_NB_CREB_TRANSCRIPTION, MOD_CONNEXIN_CX36};

constexpr bool isStage1Mechanism(uint8_t type) noexcept {
    for (uint8_t t : kStage1Mechanisms) {
        if (t == type) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Segment / synapse kinds
// ---------------------------------------------------------------------------
enum SegmentType : uint8_t {
    SEG_TYPE_SOMA          = 1,
    SEG_TYPE_NEURITE       = 2,   // axon / dendrite / AIS
    SEG_TYPE_BOUTON        = 3,
    SEG_TYPE_SPINE         = 4,
    SEG_TYPE_GLIAL_PROCESS = 5
};

enum SynapseType : uint8_t {
    SYNAPSE_TYPE_CHEMICAL         = 0,
    SYNAPSE_TYPE_ELECTRICAL       = 1,
    SYNAPSE_TYPE_DENDRITIC_BRIDGE = 2
};
inline constexpr int kSynapseTypeCount = 3;

struct Vec3 {
    double x = 0.0, y = 0.0, z = 0.0;
};

// ---------------------------------------------------------------------------
// AlignedBuffer<T, Align>: owning, 64-byte aligned contiguous storage for
// trivially copyable element types. Uses C++17 aligned operator new/delete,
// which works on 32-bit MinGW i686 where alignas(64) on std::vector elements
// or stack objects is not honoured.
// ---------------------------------------------------------------------------
template <typename T, std::size_t Align = 64>
class AlignedBuffer {
    static_assert(std::is_trivially_copyable<T>::value, "AlignedBuffer requires trivially copyable T");
    static_assert((Align & (Align - 1)) == 0 && Align >= alignof(T), "Align must be a power of two");

public:
    using value_type = T;

    AlignedBuffer() noexcept = default;
    explicit AlignedBuffer(std::size_t n, const T& fill = T{}) { assign(n, fill); }

    AlignedBuffer(const AlignedBuffer& other) : AlignedBuffer() {
        if (other.size_ != 0) {
            data_ = allocate(other.size_);
            size_ = other.size_;
            std::memcpy(static_cast<void*>(data_), other.data_, size_ * sizeof(T));
        }
    }
    AlignedBuffer(AlignedBuffer&& other) noexcept : data_(other.data_), size_(other.size_) {
        other.data_ = nullptr;
        other.size_ = 0;
    }
    AlignedBuffer& operator=(const AlignedBuffer& other) {
        if (this != &other) {
            AlignedBuffer tmp(other);
            swap(tmp);
        }
        return *this;
    }
    AlignedBuffer& operator=(AlignedBuffer&& other) noexcept {
        if (this != &other) {
            release();
            data_ = other.data_;
            size_ = other.size_;
            other.data_ = nullptr;
            other.size_ = 0;
        }
        return *this;
    }
    ~AlignedBuffer() { release(); }

    void swap(AlignedBuffer& other) noexcept {
        std::swap(data_, other.data_);
        std::swap(size_, other.size_);
    }

    // Reallocate to n elements, keeping the common prefix and filling the rest.
    void resize(std::size_t n, const T& fill = T{}) {
        if (n == size_) return;
        const T val = fill;  // `fill` may alias an element of this buffer
        T* fresh = allocate(n);
        const std::size_t keep = (std::min)(n, size_);
        if (keep != 0) std::memcpy(static_cast<void*>(fresh), data_, keep * sizeof(T));
        for (std::size_t i = keep; i < n; ++i) fresh[i] = val;
        release();
        data_ = fresh;
        size_ = n;
    }

    void assign(std::size_t n, const T& fill) {
        const T val = fill;  // copy first: `fill` may alias an element released below
        if (n != size_) {
            T* fresh = allocate(n);
            release();
            data_ = fresh;
            size_ = n;
        }
        for (std::size_t i = 0; i < n; ++i) data_[i] = val;
    }

    void fill(const T& value) noexcept {
        const T val = value;  // `value` may alias an element being overwritten
        for (std::size_t i = 0; i < size_; ++i) data_[i] = val;
    }

    void clear() noexcept { release(); }

    T*       data() noexcept { return data_; }
    const T* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    T&       operator[](std::size_t i) noexcept { return data_[i]; }
    const T& operator[](std::size_t i) const noexcept { return data_[i]; }
    T*       begin() noexcept { return data_; }
    T*       end() noexcept { return data_ + size_; }
    const T* begin() const noexcept { return data_; }
    const T* end() const noexcept { return data_ + size_; }

private:
    static T* allocate(std::size_t n) {
        if (n == 0) return nullptr;
        if (n > (std::numeric_limits<std::size_t>::max)() / sizeof(T)) throw std::bad_array_new_length();
        return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t{Align}));
    }
    void release() noexcept {
        if (data_ != nullptr) ::operator delete(static_cast<void*>(data_), std::align_val_t{Align});
        data_ = nullptr;
        size_ = 0;
    }

    T* data_ = nullptr;
    std::size_t size_ = 0;
};

// ---------------------------------------------------------------------------
// Hot segment state (touched every fast step), structure of arrays.
// Ion arrays are segment-major with stride kIonCount: [seg * kIonCount + ion].
// ---------------------------------------------------------------------------
struct SegmentHotSoA {
    std::size_t count = 0;
    AlignedBuffer<double> V_m;        // mV
    AlignedBuffer<double> I_buffer;   // pA, outward-positive membrane current at t^n
    AlignedBuffer<double> G_buffer;   // nS, tangent conductance dI/dV folded into Hines diagonal
    AlignedBuffer<double> I_ext;      // pA, injected (inward-positive) stimulus current
    AlignedBuffer<double> C_m_inv;    // 1/pF
    AlignedBuffer<double> area;       // um^2
    AlignedBuffer<double> vol;        // um^3 intracellular
    AlignedBuffer<double> vol_inv;    // 1/um^3
    AlignedBuffer<double> vol_extra;  // um^3 extracellular shell (vol * kExtraVolumeRatio)
    AlignedBuffer<double> vol_extra_inv;  // 1/um^3 (0 when there is no shell)
    AlignedBuffer<double> intra_ions; // mM
    AlignedBuffer<double> extra_ions; // mM
    AlignedBuffer<uint32_t> mod_begin; // into ModifierPoolCSR::seg_index
    AlignedBuffer<uint32_t> mod_end;

    void resize(std::size_t n) {
        count = n;
        V_m.assign(n, -70.0);
        I_buffer.assign(n, 0.0);
        G_buffer.assign(n, 0.0);
        I_ext.assign(n, 0.0);
        C_m_inv.assign(n, 0.0);
        area.assign(n, 0.0);
        vol.assign(n, 0.0);
        vol_inv.assign(n, 0.0);
        vol_extra.assign(n, 0.0);
        vol_extra_inv.assign(n, 0.0);
        intra_ions.assign(n * kIonCount, 0.0);
        extra_ions.assign(n * kIonCount, 0.0);
        mod_begin.assign(n, 0u);
        mod_end.assign(n, 0u);
    }

    double& intra(std::size_t seg, int ion) noexcept { return intra_ions[seg * kIonCount + static_cast<std::size_t>(ion)]; }
    double& extra(std::size_t seg, int ion) noexcept { return extra_ions[seg * kIonCount + static_cast<std::size_t>(ion)]; }
    double intra(std::size_t seg, int ion) const noexcept { return intra_ions[seg * kIonCount + static_cast<std::size_t>(ion)]; }
    double extra(std::size_t seg, int ion) const noexcept { return extra_ions[seg * kIonCount + static_cast<std::size_t>(ion)]; }
};

// Cold per-segment data (geometry, metabolism, slow signals).
struct SegmentCold {
    uint32_t id = 0;
    uint32_t neuron_id = 0;
    uint8_t  segment_type = SEG_TYPE_SOMA;
    Vec3     position{};
    Vec3     direction{0.0, 1.0, 0.0};
    double   length = 0.0;            // um; 0 for a spherical soma
    double   radius = 0.0;            // um
    double   C_m = 0.0;               // pF
    double   ATP_level = kAtpRest_mM; // mM
    double   temperature = kTemp37K;  // K
    double   ER_Ca2 = 0.4;            // mM
    double   transcription_signal = 0.0;
    std::array<double, kNtCount> intra_nt{};
    std::array<double, kNtCount> neurotransmitter{};  // extracellular / volume transmission
};

// ---------------------------------------------------------------------------
// Modifier pool: active modifiers only, physically grouped by ModType (then by
// segment) so kernels run over contiguous [type_begin[t], type_begin[t+1]) ranges.
// seg_index provides the per-segment view addressed by SegmentHotSoA::mod_begin/end.
// ---------------------------------------------------------------------------
struct ModifierPoolCSR {
    std::size_t count = 0;
    AlignedBuffer<uint8_t>  type;
    AlignedBuffer<uint32_t> segment;
    AlignedBuffer<uint32_t> synapse;    // bound synapse for receptors, kInvalidIndex otherwise
    AlignedBuffer<double>   density;    // channels / um^2 (or mechanism-specific scale)
    AlignedBuffer<double>   state;      // [mod * kMaxStateVars + k]
    AlignedBuffer<uint32_t> seg_index;  // modifier indices sorted by segment
    std::array<uint32_t, kModTableSize + 1> type_begin{};

    void resize(std::size_t n) {
        count = n;
        type.assign(n, 0u);
        segment.assign(n, 0u);
        synapse.assign(n, kInvalidIndex);
        density.assign(n, 0.0);
        state.assign(n * kMaxStateVars, 0.0);
        seg_index.assign(n, 0u);
        type_begin.fill(0u);
    }

    double* stateOf(std::size_t mod) noexcept { return state.data() + mod * kMaxStateVars; }
    const double* stateOf(std::size_t mod) const noexcept { return state.data() + mod * kMaxStateVars; }
    uint32_t typeBegin(uint8_t t) const noexcept { return type_begin[t]; }
    uint32_t typeEnd(uint8_t t) const noexcept { return type_begin[static_cast<std::size_t>(t) + 1]; }
};

// ---------------------------------------------------------------------------
// Synapses: dense hot arrays + list of currently active synapses.
// ---------------------------------------------------------------------------
struct SynapseHotCSR {
    std::size_t count = 0;
    AlignedBuffer<uint32_t> pre_seg;
    AlignedBuffer<uint32_t> post_seg;
    AlignedBuffer<uint8_t>  type;
    AlignedBuffer<uint8_t>  nt;              // transmitter released (NtType)
    AlignedBuffer<double>   weight;
    AlignedBuffer<double>   delay_ms;
    AlignedBuffer<int64_t>  delay_ticks;     // llround(delay_ms / dt_fast), recomputed on dt change
    AlignedBuffer<double>   RRP;             // vesicles
    AlignedBuffer<double>   RRP_max;
    AlignedBuffer<double>   RRP_recovery;    // 1/ms
    AlignedBuffer<double>   bouton_Ca;       // mM
    AlignedBuffer<double>   bouton_cav_m;
    AlignedBuffer<double>   bouton_cav_h;
    AlignedBuffer<double>   spine_Ca;        // mM
    AlignedBuffer<double>   spine_Ca_avg_accum;  // sum of spine_Ca samples over the slow window
    AlignedBuffer<double>   spine_ICa_accum;     // fC of Ca2+ current (outward positive) since last medium step
    AlignedBuffer<double>   spine_camkii;
    AlignedBuffer<double>   spine_calcineurin;
    AlignedBuffer<double>   elig_ltp;
    AlignedBuffer<double>   elig_ltd;
    AlignedBuffer<double>   syn_tag;
    AlignedBuffer<double>   rho;             // BCM modification threshold
    AlignedBuffer<double>   cleft_nt;        // mM of nt[] in the cleft
    AlignedBuffer<double>   tau_clearance;   // ms
    AlignedBuffer<double>   g_gap;           // nS, electrical synapses
    AlignedBuffer<double>   release_scale;   // Stage 2: presynaptic release-rate scale (eCB-LTD), 1.0 = Stage 1
    AlignedBuffer<uint8_t>  syn_enabled;     // Stage 2: 0 = free slot of the preallocated pool, 1 = live
    AlignedBuffer<uint32_t> active;          // indices of active chemical synapses
    // Reverse gather CSR (post segment -> enabled chemical synapses), rebuilt deterministically by
    // the engine after every structural change: synapses of segment g are
    // post_seg_syn_idx[post_seg_offset[g] .. post_seg_offset[g + 1]), in increasing synapse order.
    AlignedBuffer<uint32_t> post_seg_offset; // segment count + 1
    AlignedBuffer<uint32_t> post_seg_syn_idx;// synapse count (first gather_count entries used)
    std::size_t gather_count = 0;
    std::size_t active_count = 0;
    uint32_t spine_avg_samples = 0;

    void resize(std::size_t n) {
        count = n;
        pre_seg.assign(n, 0u);
        post_seg.assign(n, 0u);
        type.assign(n, SYNAPSE_TYPE_CHEMICAL);
        nt.assign(n, NT_GLUTAMATE);
        weight.assign(n, 1.0);
        delay_ms.assign(n, 1.0);
        delay_ticks.assign(n, 0);
        RRP.assign(n, 0.0);
        RRP_max.assign(n, 0.0);
        RRP_recovery.assign(n, 0.0);
        bouton_Ca.assign(n, kBoutonCaRest_mM);
        bouton_cav_m.assign(n, 0.0);
        bouton_cav_h.assign(n, 1.0);
        spine_Ca.assign(n, kSpineCaRest_mM);
        spine_Ca_avg_accum.assign(n, 0.0);
        spine_ICa_accum.assign(n, 0.0);
        spine_camkii.assign(n, 0.0);
        spine_calcineurin.assign(n, 0.0);
        elig_ltp.assign(n, 0.0);
        elig_ltd.assign(n, 0.0);
        syn_tag.assign(n, 0.0);
        rho.assign(n, 0.0);
        cleft_nt.assign(n, 0.0);
        tau_clearance.assign(n, kCleftTauGlu_ms);
        g_gap.assign(n, 0.0);
        release_scale.assign(n, 1.0);
        syn_enabled.assign(n, 1u);
        active.assign(n, 0u);
        post_seg_syn_idx.assign(n, 0u);
        post_seg_offset.clear();
        gather_count = 0;
        active_count = 0;
        spine_avg_samples = 0;
    }
};

// ---------------------------------------------------------------------------
// Stage 2 slow-tier plasticity, homeostasis and structural state (never touched by stepFast).
// Synapse-indexed arrays have the synapse count, neuron-indexed arrays the neuron count.
// ---------------------------------------------------------------------------
enum SynFlag : uint8_t {
    SYN_FLAG_PLASTIC          = 0x01,  // early/late plasticity and homeostasis apply
    SYN_FLAG_STRUCTURAL_LOCK  = 0x02,  // skeleton tract: never pruned
    SYN_FLAG_INHIBITORY       = 0x04,  // GABAergic (Dale's law class of the slot)
    SYN_FLAG_ECB              = 0x08,  // retrograde eCB-LTD maps into release_scale
    SYN_FLAG_DA_INVERT        = 0x10,  // D2-type postsynaptic cell: dopamine favours LTD
    SYN_FLAG_ISTDP            = 0x20   // inhibitory spike-rate plasticity (PV/FSI -> excitatory)
};

struct PlasticitySoA {
    bool enabled = false;
    std::size_t syn_count = 0;
    std::size_t neuron_count = 0;
    // Synapse-indexed.
    AlignedBuffer<double>   w_init;        // weight at creation (pruning reference)
    AlignedBuffer<double>   w_late;        // consolidated (late-phase) weight
    AlignedBuffer<double>   dw_early;      // early-phase weight change
    AlignedBuffer<double>   ecb_ltd;       // slow retrograde eCB depression trace, 0..1
    AlignedBuffer<double>   glu_integral;  // mM*ms of cleft glutamate since the last slow step
    AlignedBuffer<uint8_t>  flags;         // SynFlag bits
    AlignedBuffer<uint8_t>  weak_rounds;   // consecutive consolidation cycles below the prune level
    // Neuron-indexed.
    AlignedBuffer<uint32_t> soma;          // soma segment of each neuron
    AlignedBuffer<uint32_t> spike_window;  // somatic spikes since the last slow step (written by the driver)
    AlignedBuffer<double>   rate_ema_hz;   // firing-rate EMA (homeostasis)
    AlignedBuffer<double>   rate_target_hz;
    AlignedBuffer<double>   w_exc_cap;     // per-neuron cap on the excitatory w_late sum
    AlignedBuffer<double>   exc_sum;       // scratch: excitatory w_late sum per neuron
    AlignedBuffer<double>   coact;         // [pre * neuron_count + post] pairwise coactivity EMA, 0..1

    void resize(std::size_t n_syn, std::size_t n_neuron) {
        syn_count = n_syn;
        neuron_count = n_neuron;
        w_init.assign(n_syn, 0.0);
        w_late.assign(n_syn, 0.0);
        dw_early.assign(n_syn, 0.0);
        ecb_ltd.assign(n_syn, 0.0);
        glu_integral.assign(n_syn, 0.0);
        flags.assign(n_syn, 0u);
        weak_rounds.assign(n_syn, 0u);
        soma.assign(n_neuron, kInvalidIndex);
        spike_window.assign(n_neuron, 0u);
        rate_ema_hz.assign(n_neuron, 0.0);
        rate_target_hz.assign(n_neuron, 0.0);
        w_exc_cap.assign(n_neuron, 0.0);
        exc_sum.assign(n_neuron, 0.0);
        coact.assign(n_neuron * n_neuron, 0.0);
    }
};

// ---------------------------------------------------------------------------
// DelayWheel: per-engine circular buffer of delayed transmitter deliveries.
// Each slot holds an explicit count of (synapse, amount) events. No global state.
// ---------------------------------------------------------------------------
class DelayWheel {
public:
    struct Event {
        uint32_t synapse;
        double amount;  // mM delivered to the cleft
    };

    void configure(uint32_t max_delay_ticks, uint32_t slot_capacity = 8) {
        slots_ = max_delay_ticks + 1u;
        capacity_ = slot_capacity == 0 ? 1u : slot_capacity;
        events_.assign(static_cast<std::size_t>(slots_) * capacity_, Event{0u, 0.0});
        count_.assign(slots_, 0u);
        pending_ = 0;
    }

    uint32_t slots() const noexcept { return slots_; }
    uint32_t capacity() const noexcept { return capacity_; }
    std::size_t pending() const noexcept { return pending_; }

    // Snapshot access: events of one slot in delivery order.
    uint32_t countAt(uint32_t slot) const noexcept { return slot < slots_ ? count_[slot] : 0u; }
    const Event& eventAt(uint32_t slot, uint32_t i) const noexcept {
        return events_[static_cast<std::size_t>(slot) * capacity_ + i];
    }
    // Restore: drop every pending event, then append events slot by slot (in delivery order).
    void clearPending() noexcept {
        for (uint32_t& c : count_) c = 0u;
        pending_ = 0;
    }
    bool appendRaw(uint32_t slot, const Event& ev) {
        if (slot >= slots_) return false;
        if (count_[slot] == capacity_) grow();
        events_[static_cast<std::size_t>(slot) * capacity_ + count_[slot]] = ev;
        ++count_[slot];
        ++pending_;
        return true;
    }
    // Neutralises every in-flight event of a synapse (it is then delivered nowhere). Returns the count.
    uint32_t cancelSynapse(uint32_t synapse) noexcept {
        uint32_t n = 0;
        for (uint32_t s = 0; s < slots_; ++s) {
            for (uint32_t i = 0; i < count_[s]; ++i) {
                Event& ev = events_[static_cast<std::size_t>(s) * capacity_ + i];
                if (ev.synapse != synapse) continue;
                ev = Event{kInvalidIndex, 0.0};
                ++n;
            }
        }
        return n;
    }

    // Schedule delivery at absolute tick (now + delay). delay must be < slots().
    bool schedule(uint64_t now_tick, uint32_t delay_ticks, uint32_t synapse, double amount) {
        if (slots_ == 0 || delay_ticks >= slots_) return false;
        const uint32_t slot = static_cast<uint32_t>((now_tick + delay_ticks) % slots_);
        if (count_[slot] == capacity_) grow();
        events_[static_cast<std::size_t>(slot) * capacity_ + count_[slot]] = Event{synapse, amount};
        ++count_[slot];
        ++pending_;
        return true;
    }

    // Deliver and clear all events due at `tick`, in insertion order.
    template <typename Fn>
    void drain(uint64_t tick, Fn&& fn) {
        if (slots_ == 0) return;
        const uint32_t slot = static_cast<uint32_t>(tick % slots_);
        const uint32_t n = count_[slot];
        const std::size_t base = static_cast<std::size_t>(slot) * capacity_;
        for (uint32_t i = 0; i < n; ++i) fn(events_[base + i]);
        count_[slot] = 0;
        pending_ -= n;
    }

private:
    void grow() {
        const uint32_t new_cap = capacity_ * 2u;
        std::vector<Event> fresh(static_cast<std::size_t>(slots_) * new_cap, Event{0u, 0.0});
        for (uint32_t s = 0; s < slots_; ++s) {
            for (uint32_t i = 0; i < count_[s]; ++i) {
                fresh[static_cast<std::size_t>(s) * new_cap + i] = events_[static_cast<std::size_t>(s) * capacity_ + i];
            }
        }
        events_.swap(fresh);
        capacity_ = new_cap;
    }

    std::vector<Event> events_;
    std::vector<uint32_t> count_;
    uint32_t slots_ = 0;
    uint32_t capacity_ = 0;
    std::size_t pending_ = 0;
};

} // namespace BioCore
