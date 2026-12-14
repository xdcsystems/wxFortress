// BioCore Stage 2 test suite: the 24N / 72S / 216Syn Curator microcircuit, early -> late plasticity,
// retrograde eCB-LTD, homeostatic scaling, iSTDP, structural plasticity, ion conservation, the
// .bion v15 codec with v14 migration and corruption recovery, determinism and the tick benchmark.
// Linked into the same ut_BioCore executable as ut_BioCore.cpp (Stage 0 / 1).
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <malloc.h>
#endif

#include "BioCore/BioCuratorBrain.hpp"
#include "BioCore/BioPlasticity.hpp"
#include "BioCore/BionCodec.hpp"

// =============================================================================================
// Allocation counter (global operator new replacement). Counting is armed only around the code
// under test, so gtest's own allocations never count.
// =============================================================================================
namespace {

bool g_count_allocs = false;
std::size_t g_alloc_count = 0;

void* countedAlloc(std::size_t n) {
    if (g_count_allocs) ++g_alloc_count;
    void* p = std::malloc(n != 0 ? n : 1);
    if (p == nullptr) throw std::bad_alloc();
    return p;
}

void* countedAlignedAlloc(std::size_t n, std::size_t align) noexcept {
    if (g_count_allocs) ++g_alloc_count;
    const std::size_t a = (std::max)(align, sizeof(void*));
    const std::size_t size = n != 0 ? n : 1;
#ifdef _WIN32
    return _aligned_malloc(size, a);
#else
    void* p = nullptr;
    return posix_memalign(&p, a, size) == 0 ? p : nullptr;
#endif
}

void alignedFree(void* p) noexcept {
#ifdef _WIN32
    _aligned_free(p);
#else
    std::free(p);
#endif
}

struct AllocWindow {
    AllocWindow() noexcept {
        g_alloc_count = 0;
        g_count_allocs = true;
    }
    ~AllocWindow() { g_count_allocs = false; }
    AllocWindow(const AllocWindow&) = delete;
    AllocWindow& operator=(const AllocWindow&) = delete;
    std::size_t count() const noexcept { return g_alloc_count; }
};

} // namespace

void* operator new(std::size_t n) { return countedAlloc(n); }
void* operator new[](std::size_t n) { return countedAlloc(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    if (g_count_allocs) ++g_alloc_count;
    return std::malloc(n != 0 ? n : 1);
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    if (g_count_allocs) ++g_alloc_count;
    return std::malloc(n != 0 ? n : 1);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }
void* operator new(std::size_t n, std::align_val_t a) {
    void* p = countedAlignedAlloc(n, static_cast<std::size_t>(a));
    if (p == nullptr) throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t n, std::align_val_t a) {
    void* p = countedAlignedAlloc(n, static_cast<std::size_t>(a));
    if (p == nullptr) throw std::bad_alloc();
    return p;
}
void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
    return countedAlignedAlloc(n, static_cast<std::size_t>(a));
}
void* operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
    return countedAlignedAlloc(n, static_cast<std::size_t>(a));
}
void operator delete(void* p, std::align_val_t) noexcept { alignedFree(p); }
void operator delete[](void* p, std::align_val_t) noexcept { alignedFree(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { alignedFree(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { alignedFree(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { alignedFree(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { alignedFree(p); }

namespace {

using namespace BioCore;

// ---- Helpers ----------------------------------------------------------------------------------

// A deterministic stretch of play: breaking bricks, resonance, periodic skill shots with reward.
CuratorInput playInput(int t) {
    CuratorInput in;
    in.brick_break_rate = 8.0 + 4.0 * static_cast<double>(t % 4);
    in.resonance_norm = 0.6;
    in.dry_bounce_pressure = (t % 7 == 3) ? 0.8 : 0.2;
    in.skill_shot_impulse = (t % 3 == 0) ? 1.0 : 0.0;
    in.breach_impulse = (t % 11 == 5) ? 1.0 : 0.0;
    in.record_gap_norm = 0.5;
    in.stage_index = 3;
    in.flags = (t % 3 == 0) ? static_cast<uint8_t>(CURATOR_FLAG_REWARD) : uint8_t{0};
    return in;
}

uint32_t segmentsOf(const BioEngine& e, uint32_t neuron) {
    uint32_t n = 0;
    for (const SegmentCold& c : e.cold()) n += c.neuron_id == neuron ? 1u : 0u;
    return n;
}

uint32_t expectedSegments(uint32_t n) {
    if (n >= 10 && n <= 12) return 4u;
    if (n == 2 || n == 8 || n == 15) return 2u;
    return 3u;
}

uint32_t neuronOfSegment(const BioEngine& e, uint32_t seg) { return e.cold()[seg].neuron_id; }

// The reverse gather CSR (post segment -> enabled synapses) equals a recount from scratch.
void expectGatherMatches(const BioEngine& e) {
    const SynapseHotCSR& S = e.synapses();
    const std::size_t ns = e.segmentCount();
    ASSERT_EQ(S.post_seg_offset.size(), ns + 1);
    std::size_t enabled = 0;
    for (std::size_t i = 0; i < S.count; ++i) enabled += S.syn_enabled[i] != 0u ? 1u : 0u;
    EXPECT_EQ(S.gather_count, enabled);
    EXPECT_EQ(S.post_seg_offset[ns], enabled);
    for (std::size_t g = 0; g < ns; ++g) {
        std::vector<uint32_t> want, got;
        for (std::size_t i = 0; i < S.count; ++i) {
            if (S.syn_enabled[i] != 0u && S.post_seg[i] == g) want.push_back(static_cast<uint32_t>(i));
        }
        for (uint32_t k = S.post_seg_offset[g]; k < S.post_seg_offset[g + 1]; ++k) got.push_back(S.post_seg_syn_idx[k]);
        std::sort(got.begin(), got.end());
        EXPECT_EQ(got, want) << "segment " << g;
    }
}

std::array<double, kIonCount> conservedTotals(const BioEngine& e) {
    std::array<double, kIonCount> t{};
    for (int ion = 0; ion < kIonCount; ++ion) t[static_cast<std::size_t>(ion)] = e.conservedAmount(ion);
    return t;
}

double worstRelativeError(const BioEngine& e, const std::array<double, kIonCount>& ref) {
    double worst = 0.0;
    for (int ion = 0; ion < kIonCount; ++ion) {
        const double r = ref[static_cast<std::size_t>(ion)];
        if (r > 0.0) worst = (std::max)(worst, std::abs(e.conservedAmount(ion) - r) / r);
    }
    return worst;
}

// An unlocked live synapse of the requested Dale class whose post cell is in `module`.
uint32_t findPrunable(const BioCuratorBrain& b, bool inhibitory) {
    const SynapseHotCSR& S = b.engine().synapses();
    const PlasticitySoA& P = b.engine().plasticity();
    for (uint32_t s = 0; s < kCuratorInitialSynapses; ++s) {
        if (S.syn_enabled[s] == 0u || (P.flags[s] & SYN_FLAG_STRUCTURAL_LOCK) != 0u) continue;
        if (((P.flags[s] & SYN_FLAG_INHIBITORY) != 0u) == inhibitory) return s;
    }
    return kInvalidIndex;
}

uint32_t findLocked(const BioCuratorBrain& b) {
    const PlasticitySoA& P = b.engine().plasticity();
    for (uint32_t s = 0; s < kCuratorInitialSynapses; ++s) {
        if ((P.flags[s] & SYN_FLAG_STRUCTURAL_LOCK) != 0u && (P.flags[s] & SYN_FLAG_INHIBITORY) == 0u) return s;
    }
    return kInvalidIndex;
}

// Marks synapse s as weak (late weight far below 0.05 w_init, no early phase, no tag).
void makeWeak(BioCuratorBrain& b, uint32_t s) {
    PlasticitySoA& P = b.engine().plasticity();
    SynapseHotCSR& S = b.engine().synapses();
    P.w_late[s] = 0.001 * P.w_init[s];
    P.dw_early[s] = 0.0;
    S.syn_tag[s] = 0.0;
}

// Primes a sprout candidate pre -> post: strong coactivity and pCREB in the target cell.
void primeSprout(BioCuratorBrain& b, uint32_t pre, uint32_t post) {
    b.engine().plasticity().coact[pre * kCuratorNeurons + post] = 0.5;
    b.engine().cold()[b.somaSegment(post)].transcription_signal = 0.5;
}

std::string tempPath(const char* name) { return ::testing::TempDir() + "biocore_stage2_" + name + ".bion"; }

void removeArtifacts(const std::string& path) {
    for (const char* sfx : {"", ".bak", ".corrupt", ".tmp", ".bak.tmp"}) (void)Bion::removeFile(path + sfx);
}

bool writeRaw(const std::string& path, const std::vector<uint8_t>& bytes) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) return false;
    const bool ok = bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    return std::fclose(f) == 0 && ok;
}

std::vector<uint8_t> imageOf(const BioCuratorBrain& b) {
    std::vector<uint8_t> img;
    EXPECT_TRUE(b.encodeImage(img));
    return img;
}

void expectSameResult(const CuratorStepResult& a, const CuratorStepResult& b) {
    EXPECT_EQ(a.total_spikes, b.total_spikes);
    EXPECT_EQ(std::memcmp(&a.mean_firing_rate_hz, &b.mean_firing_rate_hz, sizeof(double)), 0);
    EXPECT_EQ(std::memcmp(&a.synchrony_index, &b.synchrony_index, sizeof(double)), 0);
    EXPECT_EQ(std::memcmp(&a.max_conservation_err, &b.max_conservation_err, sizeof(double)), 0);
    EXPECT_EQ(a.dominant_modulator, b.dominant_modulator);
    EXPECT_EQ(a.protocol_vote, b.protocol_vote);
    EXPECT_EQ(a.robot_tactic, b.robot_tactic);
    EXPECT_EQ(std::memcmp(&a.stage_pressure_bias, &b.stage_pressure_bias, sizeof(double)), 0);
    EXPECT_EQ(a.trigger_slowmo_salience, b.trigger_slowmo_salience);
    EXPECT_EQ(std::memcmp(&a.da_level, &b.da_level, sizeof(double)), 0);
    EXPECT_EQ(std::memcmp(&a.serotonin_level, &b.serotonin_level, sizeof(double)), 0);
    EXPECT_EQ(std::memcmp(&a.ecb_level, &b.ecb_level, sizeof(double)), 0);
    EXPECT_EQ(std::memcmp(&a.ne_level, &b.ne_level, sizeof(double)), 0);
}

} // namespace

// =============================================================================================
// 1. Topology
// =============================================================================================
TEST(Stage2, CuratorTopology_24N_72S_216Syn) {
    BioCuratorBrain b;
    const BioEngine& e = b.engine();
    ASSERT_EQ(e.neuronCount(), kCuratorNeurons);
    ASSERT_EQ(e.segmentCount(), kCuratorSegments);
    ASSERT_EQ(e.synapseCount(), kCuratorMaxSynapses);
    EXPECT_EQ(b.activeSynapses(), kCuratorInitialSynapses);
    EXPECT_EQ(b.freeExcitatorySlots(), kCuratorSpareExc);
    EXPECT_EQ(b.freeInhibitorySlots(), kCuratorSpareInh);

    // Compartments: 4S for the L5 columns, 2S for PV / FSI, 3S otherwise (3 x 4 + 18 x 3 + 3 x 2 = 72).
    std::array<uint32_t, 4> per_module{};
    for (uint32_t n = 0; n < kCuratorNeurons; ++n) {
        EXPECT_EQ(segmentsOf(e, n), expectedSegments(n)) << curatorNeuronName(n);
        const uint32_t soma = b.somaSegment(n), pre = b.preSegment(n), post = b.postSegment(n);
        EXPECT_EQ(e.cold()[soma].segment_type, SEG_TYPE_SOMA);
        EXPECT_EQ(neuronOfSegment(e, pre), n);
        EXPECT_EQ(neuronOfSegment(e, post), n);
        EXPECT_EQ(e.cold()[pre].segment_type, expectedSegments(n) == 4u ? SEG_TYPE_BOUTON : SEG_TYPE_NEURITE);
        if (expectedSegments(n) == 2u) {
            EXPECT_EQ(post, soma);   // no dendrite: post = soma
        } else {
            EXPECT_NE(post, soma);
        }
        ++per_module[static_cast<std::size_t>(b.moduleOf(n))];
    }
    EXPECT_EQ(per_module[0], 4u);
    EXPECT_EQ(per_module[1], 6u);
    EXPECT_EQ(per_module[2], 6u);
    EXPECT_EQ(per_module[3], 8u);
    EXPECT_STREQ(curatorNeuronName(0), "Flow_Tempo");
    EXPECT_STREQ(curatorNeuronName(20), "LC_Salience_A");
    EXPECT_STREQ(curatorNeuronName(23), "GPi_Readout_B");

    // Synapses: 216 live (bound per the pre / post rules, Dale-consistent), 120 + 48 disabled spares.
    const SynapseHotCSR& S = e.synapses();
    const ModifierPoolCSR& M = e.modifiers();
    std::vector<uint32_t> receptors(kCuratorMaxSynapses, 0u);
    std::vector<uint8_t> receptor_kind(kCuratorMaxSynapses, 0u);
    for (std::size_t j = 0; j < M.count; ++j) {
        const uint32_t s = M.synapse[j];
        if (s == kInvalidIndex) continue;
        ASSERT_LT(s, kCuratorMaxSynapses);
        ++receptors[s];
        receptor_kind[s] |= M.type[j] == MOD_NT_RECEPTOR_GABAA ? 1u : (M.type[j] == MOD_NT_RECEPTOR_AMPA ? 2u : 4u);
        EXPECT_EQ(M.segment[j], S.post_seg[s]);
    }
    for (uint32_t s = 0; s < kCuratorMaxSynapses; ++s) {
        const uint32_t pre_n = neuronOfSegment(e, S.pre_seg[s]);
        const bool gaba = S.nt[s] == NT_GABA;
        EXPECT_EQ(receptors[s], gaba ? 1u : 2u);
        EXPECT_EQ(receptor_kind[s], gaba ? 1u : 6u);
        if (s < kCuratorInitialSynapses) {
            const uint32_t post_n = neuronOfSegment(e, S.post_seg[s]);
            EXPECT_EQ(S.syn_enabled[s], 1u);
            EXPECT_GT(S.weight[s], 0.0);
            EXPECT_EQ(S.pre_seg[s], b.preSegment(pre_n));
            EXPECT_EQ(S.post_seg[s], b.postSegment(post_n));
            EXPECT_EQ(gaba, b.isInhibitory(pre_n)) << "Dale, synapse " << s;
            EXPECT_GE(S.delay_ms[s], 1.0);
            EXPECT_LE(S.delay_ms[s], 2.0);
            continue;
        }
        EXPECT_EQ(S.syn_enabled[s], 0u);
        EXPECT_EQ(S.weight[s], 0.0);
        EXPECT_EQ(gaba, s >= kCuratorInitialSynapses + kCuratorSpareExc);
    }
    expectGatherMatches(e);

    // One 200 ms tick = 4000 fast steps at 0.05 ms; dopamine never reaches the LC_Salience somata.
    const double da_lc0 = e.cold()[b.somaSegment(20)].neurotransmitter[NT_DOPAMINE];
    const double da_lc1 = e.cold()[b.somaSegment(21)].neurotransmitter[NT_DOPAMINE];
    const uint64_t steps0 = e.fastStepCounter();
    CuratorInput in;
    in.skill_shot_impulse = 1.0;
    in.flags = CURATOR_FLAG_REWARD;
    const CuratorStepResult r = b.stepSync(kCuratorTick_ms, in);
    EXPECT_EQ(e.fastStepCounter() - steps0, 4000u);
    EXPECT_EQ(b.tickCount(), 1u);
    EXPECT_GT(r.total_spikes, 0u);
    EXPECT_EQ(e.cold()[b.somaSegment(20)].neurotransmitter[NT_DOPAMINE], da_lc0);
    EXPECT_EQ(e.cold()[b.somaSegment(21)].neurotransmitter[NT_DOPAMINE], da_lc1);
    EXPECT_GT(e.cold()[b.somaSegment(4)].neurotransmitter[NT_DOPAMINE], 0.0);
    EXPECT_GT(e.cold()[b.somaSegment(10)].neurotransmitter[NT_DOPAMINE], 0.0);
    EXPECT_LE(r.max_conservation_err, 1e-9);
    EXPECT_FALSE(e.hasNonFinite());
}

// =============================================================================================
// 2. Early -> late plasticity (tagging and capture)
// =============================================================================================
TEST(Stage2, Plasticity_EarlyToLateConsolidation) {
    BioCuratorBrain b;
    const SynapseHotCSR& S = b.engine().synapses();
    const PlasticitySoA& P = b.engine().plasticity();
    for (int t = 0; t < 40; ++t) b.stepSync(kCuratorTick_ms, playInput(t));   // 8 s of rewarded play

    uint32_t tagged = 0, changed = 0;
    for (uint32_t s = 0; s < kCuratorInitialSynapses; ++s) {
        tagged += S.syn_tag[s] >= 0.5 ? 1u : 0u;
        changed += std::abs(P.dw_early[s]) > Plasticity::kThetaTag ? 1u : 0u;
        // w_eff = clamp(w_late + dw_early) after every slow step.
        EXPECT_DOUBLE_EQ(S.weight[s], clampValue(P.w_late[s] + P.dw_early[s], Plasticity::kWMin, Plasticity::kWMax));
    }
    EXPECT_GT(changed, 10u);
    EXPECT_GE(tagged, changed);   // every |dw_early| > theta_tag carries a tag

    // Expected outcome of the consolidation, computed from the pre-consolidation state.
    const double dur = 60000.0;
    const double early_decay = std::exp(-dur / Plasticity::kTauEarlyDecay_ms);
    std::vector<double> w_late0(kCuratorMaxSynapses), dw0(kCuratorMaxSynapses), weff0(kCuratorMaxSynapses);
    std::vector<int> fate(kCuratorMaxSynapses, 0);   // 1 captured, 2 waiting (tag, no pCREB), 3 decays
    uint32_t expect_captured = 0;
    for (uint32_t s = 0; s < kCuratorMaxSynapses; ++s) {
        w_late0[s] = P.w_late[s];
        dw0[s] = P.dw_early[s];
        weff0[s] = S.weight[s];
        if (S.syn_enabled[s] == 0u) continue;
        const uint32_t post_n = b.engine().cold()[S.post_seg[s]].neuron_id;
        const bool tag = S.syn_tag[s] >= 0.5;
        const bool creb = b.pCreb(post_n) >= Plasticity::kThetaCreb;
        fate[s] = tag ? (creb ? 1 : 2) : 3;
        expect_captured += fate[s] == 1 ? 1u : 0u;
    }
    ASSERT_GT(expect_captured, 0u) << "no tagged synapse with pCREB >= theta in its target cell";

    const ConsolidationStats cs = b.consolidateStep(dur);
    EXPECT_EQ(cs.captured_synapses, expect_captured);
    EXPECT_EQ(cs.active_synapses, b.activeSynapses());
    uint32_t potentiated = 0;
    for (uint32_t s = 0; s < kCuratorMaxSynapses; ++s) {
        if (fate[s] == 1) {
            // Capture moves alpha_cap of the early phase into the late weight; w_eff is preserved.
            EXPECT_NEAR(P.w_late[s], w_late0[s] + Plasticity::kAlphaCapture * dw0[s], 1e-12);
            EXPECT_NEAR(P.dw_early[s], (1.0 - Plasticity::kAlphaCapture) * dw0[s], 1e-12);
            EXPECT_NEAR(S.weight[s], weff0[s], 1e-12);
            EXPECT_LT(S.syn_tag[s], 0.5);   // consumed
            potentiated += dw0[s] > 0.0 ? 1u : 0u;
        }
        if (fate[s] == 2) EXPECT_EQ(P.dw_early[s], dw0[s]);             // waits for pCREB
        if (fate[s] == 3) EXPECT_NEAR(P.dw_early[s], dw0[s] * early_decay, 1e-15);   // fades, tau 180 s
    }
    std::printf("[stage2] after 8 s: %u synapses changed, %u tagged; consolidation captured %u (%u LTP, %u LTD)\n",
                changed, tagged, cs.captured_synapses, potentiated, cs.captured_synapses - potentiated);
    EXPECT_GT(potentiated, 0u) << "no LTP synapse was captured";
    EXPECT_GT(cs.captured_synapses - potentiated, 0u) << "no LTD synapse was captured";

    // At rest (background drive only, no game input or reward) there is no phasic dopamine: no early
    // change, no tag, and the consolidation neither captures nor sprouts.
    BioCuratorBrain rest;
    for (int t = 0; t < 40; ++t) rest.stepSync(kCuratorTick_ms, CuratorInput{});
    const SynapseHotCSR& RS = rest.engine().synapses();
    uint32_t rest_tagged = 0;
    for (uint32_t s = 0; s < kCuratorMaxSynapses; ++s) rest_tagged += RS.syn_tag[s] >= 0.5 ? 1u : 0u;
    EXPECT_EQ(rest_tagged, 0u);
    const ConsolidationStats rs = rest.consolidateStep(dur);
    EXPECT_EQ(rs.captured_synapses, 0u) << "false consolidation at rest";
    EXPECT_EQ(rs.sprouted_synapses, 0u) << "false sprouting at rest";
}

// =============================================================================================
// 3. eCB-LTD, homeostatic scaling and iSTDP stay bounded over 30 s
// =============================================================================================
TEST(Stage2, Plasticity_EcbLtdAndHomeostasis) {
    BioCuratorBrain b;
    const BioEngine& e = b.engine();
    const SynapseHotCSR& S = e.synapses();
    PlasticitySoA& P = b.engine().plasticity();
    const std::vector<double> w_init(P.w_init.begin(), P.w_init.end());
    std::vector<double> exc_sum0(kCuratorNeurons, 0.0);
    for (uint32_t s = 0; s < kCuratorInitialSynapses; ++s) {
        if ((P.flags[s] & SYN_FLAG_INHIBITORY) == 0u) exc_sum0[neuronOfSegment(e, S.post_seg[s])] += w_init[s];
        if ((P.flags[s] & SYN_FLAG_ECB) != 0u) {
            EXPECT_EQ(S.release_scale[s], Plasticity::kReleaseScaleMax);
        } else {
            EXPECT_EQ(S.release_scale[s], 1.0);
        }
    }

    const int ticks = 150;   // 30 s
    double max_rate = 0.0, min_rate = 1e9, max_step_ratio = 0.0, min_step_ratio = 1e9;
    std::vector<double> w_late_prev(P.w_late.begin(), P.w_late.end());
    for (int t = 0; t < ticks; ++t) {
        const CuratorStepResult r = b.stepSync(kCuratorTick_ms, playInput(t));
        ASSERT_TRUE(std::isfinite(r.mean_firing_rate_hz));
        max_rate = (std::max)(max_rate, r.mean_firing_rate_hz);
        min_rate = (std::min)(min_rate, r.mean_firing_rate_hz);
        // Homeostatic factor per slow step in [0.995, 1.005]: per 200 ms tick (8 slow steps) the late
        // excitatory weights move by at most 1.005^8 (the cap can only lower them further).
        for (uint32_t s = 0; s < kCuratorInitialSynapses; ++s) {
            if ((P.flags[s] & SYN_FLAG_INHIBITORY) != 0u || w_late_prev[s] <= 0.0) continue;
            const double ratio = P.w_late[s] / w_late_prev[s];
            max_step_ratio = (std::max)(max_step_ratio, ratio);
            min_step_ratio = (std::min)(min_step_ratio, ratio);
        }
        std::copy(P.w_late.begin(), P.w_late.end(), w_late_prev.begin());
        ASSERT_LE(r.max_conservation_err, 1e-9);
    }
    EXPECT_LE(max_step_ratio, std::pow(Plasticity::kHomeoFactorMax, 8.0) * (1.0 + 1e-12));
    EXPECT_GT(min_step_ratio, 0.0);
    EXPECT_GT(min_rate, 0.0);       // never silent
    EXPECT_LT(max_rate, 40.0);      // never runaway
    EXPECT_FALSE(e.hasNonFinite());

    // Weights: inside [w_min, w_max]; per-cell excitatory late sum under the W_max cap.
    std::vector<double> exc_sum(kCuratorNeurons, 0.0);
    double ecb_mean = 0.0, ecb_min = 1.0;
    uint32_t n_ecb = 0;
    for (uint32_t s = 0; s < kCuratorInitialSynapses; ++s) {
        EXPECT_GE(S.weight[s], Plasticity::kWMin);
        EXPECT_LE(S.weight[s], Plasticity::kWMax);
        if ((P.flags[s] & SYN_FLAG_INHIBITORY) == 0u) exc_sum[neuronOfSegment(e, S.post_seg[s])] += P.w_late[s];
        if ((P.flags[s] & SYN_FLAG_ECB) == 0u) {
            EXPECT_EQ(S.release_scale[s], 1.0);
            continue;
        }
        EXPECT_GE(S.release_scale[s], Plasticity::kReleaseScaleMin);
        EXPECT_LE(S.release_scale[s], Plasticity::kReleaseScaleMax);
        ecb_mean += S.release_scale[s];
        ecb_min = (std::min)(ecb_min, S.release_scale[s]);
        ++n_ecb;
    }
    for (uint32_t n = 0; n < kCuratorNeurons; ++n) {
        EXPECT_LE(exc_sum[n], Plasticity::kExcCapFactor * exc_sum0[n] * (1.0 + 1e-9)) << curatorNeuronName(n);
    }
    ASSERT_GT(n_ecb, 0u);
    ecb_mean /= static_cast<double>(n_ecb);
    // Retrograde eCB-LTD: the activity-driven CB1 drive lowered presynaptic release.
    EXPECT_LT(ecb_mean, Plasticity::kReleaseScaleMax - 0.05);
    EXPECT_LT(ecb_min, ecb_mean);

    // iSTDP: a runaway excitatory target (rate EMA > 2.5 x target) strengthens its PV / FSI inhibition;
    // the other iSTDP synapses relax toward their initial weight.
    const uint32_t target = 10;
    P.rate_ema_hz[target] = 10.0 * P.rate_target_hz[target];
    std::vector<double> w_before(P.w_late.begin(), P.w_late.end());
    for (int t = 0; t < 10; ++t) b.stepSync(kCuratorTick_ms, CuratorInput{});
    uint32_t grown = 0, onto_target = 0;
    for (uint32_t s = 0; s < kCuratorInitialSynapses; ++s) {
        if ((P.flags[s] & SYN_FLAG_ISTDP) == 0u) continue;
        if (S.post_seg[s] == b.postSegment(target)) {
            ++onto_target;
            grown += P.w_late[s] > w_before[s] ? 1u : 0u;
            continue;
        }
        EXPECT_LE(std::abs(P.w_late[s] - w_init[s]), std::abs(w_before[s] - w_init[s]) + 1e-12);
    }
    EXPECT_GT(onto_target, 0u);
    EXPECT_EQ(grown, onto_target);
    std::printf("[stage2] 30 s: rate %.2f..%.2f Hz, w_late step ratio %.5f..%.5f, eCB release_scale mean %.3f min %.3f, "
                "iSTDP grew %u/%u\n", min_rate, max_rate, min_step_ratio, max_step_ratio, ecb_mean, ecb_min, grown,
                onto_target);
}

// =============================================================================================
// 4. Structural plasticity: pruning, sprouting, allocation-free, gather CSR
// =============================================================================================
TEST(Stage2, StructuralPlasticity_PruningAndSprouting) {
    BioCuratorBrain b;
    const BioEngine& e = b.engine();
    const SynapseHotCSR& S = e.synapses();
    const PlasticitySoA& P = e.plasticity();
    for (int t = 0; t < 2; ++t) b.stepSync(kCuratorTick_ms, playInput(t));   // warm-up (first-tick setup)
    const std::array<double, kIonCount> ref = conservedTotals(e);

    // Pruning: a weak unlocked synapse goes after three consolidation rounds; a weak locked one stays.
    const uint32_t weak_exc = findPrunable(b, false), weak_inh = findPrunable(b, true), locked = findLocked(b);
    ASSERT_NE(weak_exc, kInvalidIndex);
    ASSERT_NE(weak_inh, kInvalidIndex);
    ASSERT_NE(locked, kInvalidIndex);
    const uint32_t free_exc0 = b.freeExcitatorySlots(), free_inh0 = b.freeInhibitorySlots();
    std::size_t allocs = 0;
    ConsolidationStats total{};
    for (int round = 0; round < 3; ++round) {
        for (uint32_t s : {weak_exc, weak_inh, locked}) makeWeak(b, s);
        ConsolidationStats cs;
        {
            AllocWindow w;
            b.stepSync(kCuratorTick_ms, playInput(round));
            for (uint32_t s : {weak_exc, weak_inh, locked}) makeWeak(b, s);
            cs = b.consolidateStep(30000.0);
            allocs += w.count();
        }
        total.pruned_synapses += cs.pruned_synapses;
        if (round < 2) {
            EXPECT_EQ(cs.pruned_synapses, 0u) << "round " << round;
            EXPECT_EQ(S.syn_enabled[weak_exc], 1u);
        }
    }
    EXPECT_EQ(total.pruned_synapses, 2u);
    EXPECT_EQ(S.syn_enabled[weak_exc], 0u);
    EXPECT_EQ(S.syn_enabled[weak_inh], 0u);
    EXPECT_EQ(S.syn_enabled[locked], 1u);
    EXPECT_EQ(S.weight[weak_exc], 0.0);
    EXPECT_EQ(S.bouton_Ca[weak_exc], kBoutonCaRest_mM);   // the bouton Ca2+ went back to its shell
    EXPECT_EQ(b.freeExcitatorySlots(), free_exc0 + 1u);
    EXPECT_EQ(b.freeInhibitorySlots(), free_inh0 + 1u);
    EXPECT_EQ(b.activeSynapses(), kCuratorInitialSynapses - 2u);
    EXPECT_LE(worstRelativeError(e, ref), 1e-9);
    expectGatherMatches(e);

    // Sprouting: M1 -> M2 (Flow_Pressure -> Str_D2_A, glutamatergic), M2 -> M3 (Str_D1_A -> Escalator_A,
    // GABAergic); an M4 pair (VTA -> LC) is never a sprout candidate.
    const std::size_t active0 = b.activeSynapses();
    const uint32_t free_exc1 = b.freeExcitatorySlots(), free_inh1 = b.freeInhibitorySlots();
    primeSprout(b, 1, 6);
    primeSprout(b, 4, 13);
    primeSprout(b, 16, 20);
    ConsolidationStats cs;
    {
        AllocWindow w;
        cs = b.consolidateStep(1000.0);
        allocs += w.count();
    }
    EXPECT_EQ(cs.sprouted_synapses, 2u);
    EXPECT_EQ(b.activeSynapses(), active0 + 2u);
    EXPECT_EQ(b.freeExcitatorySlots(), free_exc1 - 1u);
    EXPECT_EQ(b.freeInhibitorySlots(), free_inh1 - 1u);
    uint32_t found_exc = 0, found_inh = 0, found_m4 = 0;
    for (uint32_t s = 0; s < kCuratorMaxSynapses; ++s) {
        if (S.syn_enabled[s] == 0u) continue;
        const bool new_slot = s >= kCuratorInitialSynapses || s == weak_exc || s == weak_inh;
        if (!new_slot) continue;
        if (S.pre_seg[s] == b.preSegment(1) && S.post_seg[s] == b.postSegment(6)) {
            ++found_exc;
            EXPECT_EQ(S.nt[s], NT_GLUTAMATE);
            EXPECT_GT(S.weight[s], 0.0);
            EXPECT_EQ(P.w_init[s], P.w_late[s]);
        }
        if (S.pre_seg[s] == b.preSegment(4) && S.post_seg[s] == b.postSegment(13)) {
            ++found_inh;
            EXPECT_EQ(S.nt[s], NT_GABA);
        }
        if (S.pre_seg[s] == b.preSegment(16) && S.post_seg[s] == b.postSegment(20)) ++found_m4;
    }
    EXPECT_EQ(found_exc, 1u);
    EXPECT_EQ(found_inh, 1u);
    EXPECT_EQ(found_m4, 0u);
    // Recycled slots come from the deterministic LIFO free lists: the pruned slots are reused first.
    EXPECT_EQ(S.syn_enabled[weak_exc], 1u);
    EXPECT_EQ(S.syn_enabled[weak_inh], 1u);
    // Receptors moved with the slot.
    const ModifierPoolCSR& M = e.modifiers();
    for (std::size_t j = 0; j < M.count; ++j) {
        if (M.synapse[j] == weak_exc || M.synapse[j] == weak_inh) EXPECT_EQ(M.segment[j], S.post_seg[M.synapse[j]]);
    }
    expectGatherMatches(e);

    // The new synapses transmit, still without a single heap allocation in the hot loop.
    {
        AllocWindow w;
        for (int t = 0; t < 3; ++t) b.stepSync(kCuratorTick_ms, playInput(t));
        allocs += w.count();
    }
    EXPECT_EQ(allocs, 0u) << "heap allocations in stepSync / consolidateStep";
    EXPECT_LE(worstRelativeError(e, ref), 1e-9);
    EXPECT_FALSE(e.hasNonFinite());
}

// =============================================================================================
// 5. Ion conservation across plasticity, pruning, sprouting and consolidation
// =============================================================================================
TEST(Stage2, IonConservation_AcrossPlasticityAndConsolidation) {
    BioCuratorBrain b;
    const BioEngine& e = b.engine();
    const std::array<double, kIonCount> ref = conservedTotals(e);
    double worst = 0.0;
    for (int cycle = 0; cycle < 3; ++cycle) {
        for (int t = 0; t < 5; ++t) {
            b.stepSync(kCuratorTick_ms, playInput(cycle * 5 + t));
            worst = (std::max)(worst, worstRelativeError(e, ref));
        }
        // Force structural changes in every cycle: a weak synapse and two sprout candidates.
        const uint32_t s = findPrunable(b, cycle % 2 == 1);
        ASSERT_NE(s, kInvalidIndex);
        for (int round = 0; round < 3; ++round) {
            makeWeak(b, s);
            b.consolidateStep(20000.0);
            worst = (std::max)(worst, worstRelativeError(e, ref));
        }
        EXPECT_EQ(b.engine().synapses().syn_enabled[s], 0u);
        primeSprout(b, static_cast<uint32_t>(cycle), 5);
        primeSprout(b, 9, static_cast<uint32_t>(10 + cycle));
        const ConsolidationStats cs = b.consolidateStep(20000.0);
        EXPECT_GE(cs.sprouted_synapses, 1u);
        worst = (std::max)(worst, worstRelativeError(e, ref));
    }
    for (int t = 0; t < 5; ++t) {
        b.stepSync(kCuratorTick_ms, playInput(t));
        worst = (std::max)(worst, worstRelativeError(e, ref));
    }
    std::printf("[stage2] worst relative ion-amount error (all %d species, incl. ER, buffers, reservoir): %.3e; "
                "brain's own Na/K/Ca/Cl monitor %.3e\n", kIonCount, worst, b.worstConservationError());
    EXPECT_LE(worst, 1e-9);
    EXPECT_LE(b.worstConservationError(), 1e-9);
    EXPECT_FALSE(e.hasNonFinite());
}

// =============================================================================================
// 6. .bion v15 round trip, v14 migration and corruption recovery
// =============================================================================================
TEST(Stage2, BionV15_RoundTrip_V14Migration_AndCorruptionRecovery) {
    // A state with history: plasticity, a pruned and a sprouted slot, then stopped right after a
    // spike so that the delay wheel holds pending events.
    BioCuratorBrain a(0x1234ABCDull);
    for (int t = 0; t < 4; ++t) a.stepSync(kCuratorTick_ms, playInput(t));
    const uint32_t s = findPrunable(a, false);
    ASSERT_NE(s, kInvalidIndex);
    for (int round = 0; round < 3; ++round) {
        makeWeak(a, s);
        a.consolidateStep(10000.0);
    }
    primeSprout(a, 0, 7);
    ASSERT_GE(a.consolidateStep(10000.0).sprouted_synapses, 1u);
    for (int k = 0; k < 4000 && a.engine().delayWheel().pending() == 0u; ++k) a.stepSync(0.05, playInput(k));
    ASSERT_GT(a.engine().delayWheel().pending(), 0u);

    // In-memory v15 round trip: bit-exact continuation.
    std::vector<uint8_t> img = imageOf(a);
    {
        Bion::BionDocument doc;
        ASSERT_EQ(Bion::decode(img.data(), img.size(), doc), Bion::Status::Ok);
        EXPECT_EQ(doc.version, Bion::kVersionV15);
        EXPECT_EQ(doc.v15.struct_schema_hash, Bion::kV15SchemaHash);
        EXPECT_EQ(doc.v15.active_synapses, a.activeSynapses());
        EXPECT_EQ(doc.v15.max_synapses, kCuratorMaxSynapses);
        EXPECT_EQ(doc.v15.fast_step_counter, a.engine().fastStepCounter());
        EXPECT_EQ(doc.v15.rng, a.engine().rngState());
        EXPECT_EQ(Bion::crc32c(img.data(), img.size() - 4u), Bion::readU32LE(img.data() + img.size() - 4u));
    }
    BioCuratorBrain b(1);
    LoadStatus st = LoadStatus::ResetToDefault;
    ASSERT_TRUE(b.decodeImage(img.data(), img.size(), st));
    EXPECT_EQ(st, LoadStatus::LoadedV15);
    EXPECT_EQ(b.seed(), a.seed());
    EXPECT_EQ(b.tickCount(), a.tickCount());
    EXPECT_EQ(b.engine().rngState(), a.engine().rngState());
    EXPECT_EQ(b.engine().delayWheel().pending(), a.engine().delayWheel().pending());
    EXPECT_EQ(b.engine().forceSmoothingPending(), a.engine().forceSmoothingPending());
    EXPECT_EQ(b.activeSynapses(), a.activeSynapses());
    EXPECT_EQ(b.freeExcitatorySlots(), a.freeExcitatorySlots());
    EXPECT_EQ(b.freeInhibitorySlots(), a.freeInhibitorySlots());
    EXPECT_EQ(imageOf(b), img);   // re-encoding the loaded state gives the identical image
    expectGatherMatches(b.engine());
    for (int t = 0; t < 3; ++t) {
        const CuratorStepResult ra = a.stepSync(kCuratorTick_ms, playInput(t));
        const CuratorStepResult rb = b.stepSync(kCuratorTick_ms, playInput(t));
        expectSameResult(ra, rb);
    }
    a.consolidateStep(5000.0);
    b.consolidateStep(5000.0);
    EXPECT_EQ(imageOf(a), imageOf(b)) << "v15 continuation is not bit-exact";

    // v14 migration: a plain v14 image of the same circuit loads onto the canonical preset.
    {
        std::vector<uint8_t> v14;
        ASSERT_EQ(Bion::encode(a.exportDocument(), v14), Bion::Status::Ok);
        BioCuratorBrain m(7);
        ASSERT_TRUE(m.decodeImage(v14.data(), v14.size(), st));
        EXPECT_EQ(st, LoadStatus::MigratedV14);
        EXPECT_EQ(m.activeSynapses(), a.activeSynapses());
        const SynapseHotCSR& SA = a.engine().synapses();
        const SynapseHotCSR& SM = m.engine().synapses();
        for (uint32_t i = 0; i < kCuratorMaxSynapses; ++i) {
            EXPECT_EQ(SM.syn_enabled[i], SA.syn_enabled[i]);
            EXPECT_EQ(SM.pre_seg[i], SA.pre_seg[i]);
            EXPECT_EQ(SM.post_seg[i], SA.post_seg[i]);
            EXPECT_EQ(SM.weight[i], static_cast<double>(static_cast<float>(SA.weight[i])));
        }
        for (uint32_t g = 0; g < kCuratorSegments; ++g) EXPECT_EQ(m.engine().V(g), a.engine().V(g));
        expectGatherMatches(m.engine());
        const CuratorStepResult r = m.stepSync(kCuratorTick_ms, playInput(0));
        EXPECT_LE(r.max_conservation_err, 1e-9);
        EXPECT_FALSE(m.engine().hasNonFinite());
        // A version-15 header with no extension block is BadVersion; a block cut inside its fixed
        // overhead is Truncated.
        Bion::BionDocument cut;
        std::vector<uint8_t> t(img.begin(), img.begin() + static_cast<std::ptrdiff_t>(v14.size() + 5u));
        EXPECT_EQ(Bion::decode(t.data(), t.size(), cut), Bion::Status::Truncated);
        t.resize(v14.size());
        EXPECT_EQ(Bion::decode(t.data(), t.size(), cut), Bion::Status::BadVersion);
    }

    // Malformed images are rejected without touching the loaded state.
    {
        const std::vector<uint8_t> before = imageOf(b);
        std::vector<uint8_t> bad = img;
        bad[bad.size() / 2] ^= 0x10u;   // bit flip: crc32c mismatch
        EXPECT_FALSE(b.decodeImage(bad.data(), bad.size(), st));
        bad.assign(img.begin(), img.begin() + static_cast<std::ptrdiff_t>(img.size() - 9u));   // truncated
        EXPECT_FALSE(b.decodeImage(bad.data(), bad.size(), st));
        // NaN with a valid crc: inject into the engine snapshot (first V_m) and re-encode.
        Bion::BionDocument doc;
        ASSERT_EQ(Bion::decode(img.data(), img.size(), doc), Bion::Status::Ok);
        uint8_t pattern[8];
        Bion::writeF64LE(pattern, doc.segments[0].V_m);
        auto it = std::search(doc.v15_payload.begin(), doc.v15_payload.end(), pattern, pattern + 8);
        ASSERT_NE(it, doc.v15_payload.end());
        Bion::writeF64LE(&*it, std::nan(""));
        std::vector<uint8_t> nan_img;
        ASSERT_EQ(Bion::encode(doc, nan_img), Bion::Status::Ok);
        EXPECT_FALSE(b.decodeImage(nan_img.data(), nan_img.size(), st));
        EXPECT_EQ(imageOf(b), before);
        // A negative ion concentration with a valid crc is outside the snapshot's domain bounds.
        BioCuratorBrain ref(1);
        ASSERT_TRUE(ref.decodeImage(img.data(), img.size(), st));
        ASSERT_EQ(Bion::decode(img.data(), img.size(), doc), Bion::Status::Ok);
        Bion::writeF64LE(pattern, ref.engine().intra(0, ION_NA));
        it = std::search(doc.v15_payload.begin(), doc.v15_payload.end(), pattern, pattern + 8);
        ASSERT_NE(it, doc.v15_payload.end());
        Bion::writeF64LE(&*it, -1.0);
        std::vector<uint8_t> neg_img;
        ASSERT_EQ(Bion::encode(doc, neg_img), Bion::Status::Ok);
        EXPECT_FALSE(b.decodeImage(neg_img.data(), neg_img.size(), st));
        EXPECT_EQ(imageOf(b), before);
    }

    // Files: atomic save with .bak, quarantine of a corrupt file, fallback to the backup, reset.
    const std::string path = tempPath("roundtrip");
    removeArtifacts(path);
    BioCuratorBrain f(0x5151ull);
    for (int t = 0; t < 2; ++t) f.stepSync(kCuratorTick_ms, playInput(t));
    ASSERT_TRUE(f.saveAtomic(path));
    const std::vector<uint8_t> first = imageOf(f);
    EXPECT_FALSE(Bion::fileExists(path + ".bak"));
    f.stepSync(kCuratorTick_ms, playInput(2));
    ASSERT_TRUE(f.saveAtomic(path));   // the first image is now the backup
    const std::vector<uint8_t> second = imageOf(f);
    EXPECT_TRUE(Bion::fileExists(path + ".bak"));
    EXPECT_FALSE(Bion::fileExists(path + ".tmp"));
    EXPECT_FALSE(Bion::fileExists(path + ".bak.tmp"));
    {
        std::vector<uint8_t> bak;
        ASSERT_TRUE(Bion::readFileBytes(path + ".bak", bak));
        EXPECT_EQ(bak, first);
    }
    {
        BioCuratorBrain g(9);
        EXPECT_EQ(g.loadValidated(path, 9), LoadStatus::LoadedV15);
        EXPECT_EQ(imageOf(g), second);
    }
    {
        // Bit flip in the main file -> quarantined as .corrupt, backup restored.
        std::vector<uint8_t> bytes;
        ASSERT_TRUE(Bion::readFileBytes(path, bytes));
        bytes[bytes.size() / 3] ^= 0x01u;
        ASSERT_TRUE(writeRaw(path, bytes));
        BioCuratorBrain g(9);
        EXPECT_EQ(g.loadValidated(path, 9), LoadStatus::RecoveredFromBackup);
        EXPECT_EQ(imageOf(g), first);
        EXPECT_TRUE(Bion::fileExists(path + ".corrupt"));
        EXPECT_FALSE(Bion::fileExists(path));
    }
    {
        // Truncated backup and no main file -> canonical preset with the fallback seed.
        std::vector<uint8_t> bytes;
        ASSERT_TRUE(Bion::readFileBytes(path + ".bak", bytes));
        bytes.resize(bytes.size() / 2);
        ASSERT_TRUE(writeRaw(path + ".bak", bytes));
        BioCuratorBrain g(9);
        g.stepSync(kCuratorTick_ms, playInput(0));
        EXPECT_EQ(g.loadValidated(path, 0x77ull), LoadStatus::ResetToDefault);
        EXPECT_EQ(g.seed(), 0x77ull);
        EXPECT_EQ(g.tickCount(), 0u);
        EXPECT_EQ(imageOf(g), imageOf(BioCuratorBrain(0x77ull)));
    }
    {
        // A v14 file migrates.
        std::vector<uint8_t> v14;
        ASSERT_EQ(Bion::encode(f.exportDocument(), v14), Bion::Status::Ok);
        ASSERT_TRUE(writeRaw(path, v14));
        BioCuratorBrain g(9);
        EXPECT_EQ(g.loadValidated(path, 0x99ull), LoadStatus::MigratedV14);
        EXPECT_EQ(g.seed(), 0x99ull);
        EXPECT_EQ(g.activeSynapses(), f.activeSynapses());
        // The next save replaces the existing (truncated) backup with the previous main file.
        ASSERT_TRUE(f.saveAtomic(path));
        std::vector<uint8_t> bak, main_file;
        ASSERT_TRUE(Bion::readFileBytes(path + ".bak", bak));
        ASSERT_TRUE(Bion::readFileBytes(path, main_file));
        EXPECT_EQ(bak, v14);
        EXPECT_EQ(main_file, imageOf(f));
        EXPECT_FALSE(Bion::fileExists(path + ".tmp"));
        EXPECT_FALSE(Bion::fileExists(path + ".bak.tmp"));
    }
    removeArtifacts(path);
}

// =============================================================================================
// 7. Determinism
// =============================================================================================
TEST(Stage2, Determinism_BitExactAcrossRuns) {
    auto run = [](uint64_t seed, std::vector<CuratorStepResult>& results) {
        BioCuratorBrain b(seed);
        for (int t = 0; t < 6; ++t) {
            results.push_back(b.stepSync(kCuratorTick_ms, playInput(t)));
            if (t == 3) {
                primeSprout(b, 1, 4);
                b.consolidateStep(10000.0);
            }
        }
        return imageOf(b);
    };
    std::vector<CuratorStepResult> r1, r2, r3;
    const std::vector<uint8_t> i1 = run(kCuratorDefaultSeed, r1);
    const std::vector<uint8_t> i2 = run(kCuratorDefaultSeed, r2);
    const std::vector<uint8_t> i3 = run(kCuratorDefaultSeed + 1u, r3);
    ASSERT_EQ(r1.size(), r2.size());
    for (std::size_t k = 0; k < r1.size(); ++k) expectSameResult(r1[k], r2[k]);
    EXPECT_EQ(i1, i2);
    EXPECT_NE(i1, i3);   // the seed drives the background kicks

    // Reset restores the canonical preset exactly.
    BioCuratorBrain b(kCuratorDefaultSeed);
    const std::vector<uint8_t> fresh = imageOf(b);
    b.stepSync(kCuratorTick_ms, playInput(0));
    b.reset(kCuratorDefaultSeed);
    EXPECT_EQ(imageOf(b), fresh);
}

// =============================================================================================
// 8. Scale invariance: 8 x 25 ms (watchdog floor) reproduce 1 x 200 ms (nominal) exactly
// =============================================================================================
namespace {

// The 200 ms window and the flag holds: a 25 ms sub-tick carries the flags on its first call only.
CuratorInput scaleScenario(int t) {
    CuratorInput in;
    in.brick_break_rate = 6.0;
    in.record_gap_norm = 0.3;
    in.stage_index = 2;
    switch (t % 6) {
    case 0:   // reward burst on a skill shot
        in.skill_shot_impulse = 1.0;
        in.resonance_norm = 0.5;
        in.flags = CURATOR_FLAG_REWARD;
        break;
    case 1:   // breach: life lost, punishment
        in.breach_impulse = 1.0;
        in.dry_bounce_pressure = 0.6;
        in.flags = static_cast<uint8_t>(CURATOR_FLAG_LIFE_LOST | CURATOR_FLAG_PUNISH);
        break;
    case 2:   // hot x8 streak
        in.resonance_norm = 1.0;
        in.skill_shot_impulse = 0.8;
        in.brick_break_rate = 12.0;
        break;
    case 3:   // neutral
        break;
    case 4:   // stage cleared (+ reward)
        in.resonance_norm = 0.7;
        in.flags = static_cast<uint8_t>(CURATOR_FLAG_STAGE_CLEARED | CURATOR_FLAG_REWARD);
        break;
    default:   // calm
        in.resonance_norm = 0.3;
        in.skill_shot_impulse = 0.5;
        break;
    }
    return in;
}

// Nominal vs scaled tier: every readout bit-exact except the two call-size diagnostics. total_spikes
// counts one call. max_conservation_err is a running worst sampled after every slow step and at the end
// of every call; the preset leaves the fast-step counter at 10, so the slow steps (every 500 fast steps)
// fall inside the scaled calls and the scaled brain samples a superset of the same states. On i686 one
// of those extra samples differs by 1 ulp. The per-state error itself is compared bit-exactly by the
// caller (conservationErrorNow at each 200 ms boundary); expectSameResult() stays strict for the
// determinism and .bion round-trip checks.
void expectSameReadout(const CuratorStepResult& nominal, const CuratorStepResult& scaled) {
    CuratorStepResult x = nominal;
    x.total_spikes = scaled.total_spikes;
    x.max_conservation_err = scaled.max_conservation_err;
    expectSameResult(x, scaled);
    EXPECT_GE(scaled.max_conservation_err, nominal.max_conservation_err);
    EXPECT_LE(scaled.max_conservation_err, 1e-9);
}

std::array<uint32_t, kCuratorNeurons> windowOf(const BioCuratorBrain& b) {
    std::array<uint32_t, kCuratorNeurons> w{};
    for (uint32_t n = 0; n < kCuratorNeurons; ++n) w[n] = b.windowSpikes(n);
    return w;
}

constexpr std::size_t kWinTailBytes = 4u + 8u * kCuratorFlagBits + 4u + 8u + 8u + kCuratorNeurons * kCuratorReadoutBins;

// `ticks` nominal 200 ms calls against `sub` calls of 200 / sub ms each (flags on the first call only,
// as the bridge drains them): the same kicks, RNG draws, spikes, window, holds and readouts.
void expectTierEquivalence(int sub, int ticks) {
    SCOPED_TRACE(sub);
    const double sub_ms = kCuratorTick_ms / sub;
    BioCuratorBrain nominal, scaled;
    std::size_t allocs = 0;
    for (int t = 0; t < ticks; ++t) {
        SCOPED_TRACE(t);
        const CuratorInput in = scaleScenario(t);
        const CuratorStepResult rn = nominal.stepSync(kCuratorTick_ms, in);
        CuratorStepResult rs{};
        uint32_t scaled_spikes = 0;
        for (int k = 0; k < sub; ++k) {
            CuratorInput part = in;
            if (k > 0) part.flags = 0u;   // the bridge drains one-shot flags exactly once
            {
                AllocWindow w;
                rs = scaled.stepSync(sub_ms, part);
                if (t > 0) allocs += w.count();
            }
            scaled_spikes += rs.total_spikes;
            // Holds: a flag of this tick stays armed for exactly 200 ms of biological time.
            for (uint32_t bit = 0; bit < kCuratorFlagBits; ++bit) {
                const double want = (in.flags & (1u << bit)) != 0u ? kCuratorTick_ms - sub_ms * (k + 1) : 0.0;
                EXPECT_DOUBLE_EQ(scaled.flagHoldMs(bit), want) << "sub " << k << " bit " << bit;
            }
            EXPECT_LE(rs.max_conservation_err, 1e-9);
        }
        for (uint32_t bit = 0; bit < kCuratorFlagBits; ++bit) EXPECT_EQ(nominal.flagHoldMs(bit), 0.0);
        EXPECT_DOUBLE_EQ(nominal.readoutWindowMs(), kCuratorTick_ms);
        EXPECT_DOUBLE_EQ(scaled.readoutWindowMs(), kCuratorTick_ms);
        // The 40 x 5 ms window holds exactly the latest 200 ms in both brains: at the nominal tier
        // it equals the tick itself, and the scaled calls reproduce the same spikes bin for bin.
        EXPECT_EQ(windowOf(nominal), windowOf(scaled));
        for (uint32_t n = 0; n < kCuratorNeurons; ++n) EXPECT_EQ(nominal.windowSpikes(n), nominal.lastTickSpikes(n));
        EXPECT_EQ(rn.total_spikes, scaled_spikes);
        // The same state at the 200 ms boundary: the conservation error of that state is bit-exact.
        const double en = nominal.conservationErrorNow(), es = scaled.conservationErrorNow();
        EXPECT_EQ(std::memcmp(&en, &es, sizeof(double)), 0) << en << " vs " << es;
        expectSameReadout(rn, rs);
        EXPECT_LE(rn.max_conservation_err, 1e-9);
    }
    EXPECT_EQ(allocs, 0u) << "heap allocations in " << sub_ms << " ms stepSync";
    EXPECT_EQ(nominal.engine().rngState(), scaled.engine().rngState());
    EXPECT_EQ(nominal.engine().fastStepCounter(), scaled.engine().fastStepCounter());
    EXPECT_EQ(scaled.tickCount(), static_cast<uint64_t>(sub) * nominal.tickCount());
}

} // namespace

TEST(Stage2, ScaleInvariance_25msVs200ms) {
    constexpr int kSub = 8;
    constexpr double kSubMs = kCuratorTick_ms / kSub;
    static_assert(kCuratorReadoutBins * kCuratorReadoutBin_ms == kCuratorTick_ms, "the window spans one nominal tick");

    // 1. Bit-exact equivalence over reward, breach, streak, neutral and stage-clear ticks, at every
    //    scaled tier (8 x 25 ms over two scenario cycles, 4 x 50 ms and 2 x 100 ms over one).
    expectTierEquivalence(kSub, 12);
    expectTierEquivalence(4, 6);
    expectTierEquivalence(2, 6);

    // 2. The 25 ms tier is alive: votes, modulator dominance and phasic salience are all reachable.
    BioCuratorBrain b(0xD1CEull);
    uint32_t votes = 0, ticks = 0, dominant = 0, salience = 0, reward_dominant = 0;
    double worst = 0.0;
    for (int t = 0; t < 30; ++t) {
        const CuratorInput in = scaleScenario(t);
        for (int k = 0; k < kSub; ++k) {
            CuratorInput sub = in;
            if (k > 0) sub.flags = 0u;
            const CuratorStepResult r = b.stepSync(kSubMs, sub);
            ++ticks;
            votes += r.protocol_vote != ProtocolVote::Neutral ? 1u : 0u;
            dominant += r.dominant_modulator != Neuromodulator::None ? 1u : 0u;
            salience += r.trigger_slowmo_salience ? 1u : 0u;
            if ((in.flags & CURATOR_FLAG_REWARD) != 0u && r.dominant_modulator == Neuromodulator::Dopamine) ++reward_dominant;
            worst = (std::max)(worst, b.conservationErrorNow());
        }
    }
    std::printf("[stage2] 25 ms tier, %u ticks: protocol_vote active %u, dominant modulator %u (DA on reward ticks %u), "
                "slow-mo salience %u, worst conservation %.3e\n", ticks, votes, dominant, reward_dominant, salience, worst);
    EXPECT_GE(votes, ticks / 5u) << "protocol_vote stuck at Neutral at 25 ms";
    EXPECT_GT(dominant, 0u);
    EXPECT_GT(reward_dominant, 0u) << "no dopamine dominance during the reward hold";
    EXPECT_GT(salience, 0u) << "trigger_slowmo_salience unreachable at 25 ms";
    EXPECT_LE(worst, 1e-9);
    EXPECT_LE(b.worstConservationError(), 1e-9);

    // 3. .bion v15 round trip mid-window (head bin part-filled, flags still held): bit-exact.
    BioCuratorBrain a(0x2525ull);
    for (int t = 0; t < 3; ++t) a.stepSync(kCuratorTick_ms, scaleScenario(t));
    a.stepSync(kSubMs, scaleScenario(0));                 // re-arms REWARD
    a.stepSync(kSubMs + 2.5, scaleScenario(3));           // mid-bin
    ASSERT_GT(a.flagHoldMs(0), 0.0);
    ASSERT_LT(a.flagHoldMs(0), kCuratorTick_ms);
    std::vector<uint8_t> img = imageOf(a);
    BioCuratorBrain c(1);
    LoadStatus st = LoadStatus::ResetToDefault;
    ASSERT_TRUE(c.decodeImage(img.data(), img.size(), st));
    EXPECT_EQ(st, LoadStatus::LoadedV15);
    EXPECT_EQ(imageOf(c), img);
    EXPECT_EQ(windowOf(c), windowOf(a));
    EXPECT_EQ(c.readoutWindowMs(), a.readoutWindowMs());
    for (uint32_t bit = 0; bit < kCuratorFlagBits; ++bit) EXPECT_EQ(c.flagHoldMs(bit), a.flagHoldMs(bit));
    for (int t = 0; t < 10; ++t) {
        SCOPED_TRACE(t);
        const CuratorInput in = scaleScenario(t);
        expectSameResult(a.stepSync(kSubMs, in), c.stepSync(kSubMs, in));
    }
    EXPECT_EQ(imageOf(a), imageOf(c)) << "v15 continuation after 25 ms ticks is not bit-exact";

    // 4. Legacy v1.5.0 image: the curator block ends right after the result (no "CRW1" tail).
    img = imageOf(a);
    Bion::BionDocument doc;
    ASSERT_EQ(Bion::decode(img.data(), img.size(), doc), Bion::Status::Ok);
    ASSERT_GT(doc.v15_payload.size(), kWinTailBytes);
    const std::size_t tail = doc.v15_payload.size() - kWinTailBytes;
    ASSERT_EQ(Bion::readU32LE(doc.v15_payload.data() + tail), 0x31575243u);   // "CRW1"
    auto reencode = [&doc](std::vector<uint8_t> payload) {
        Bion::BionDocument d = doc;
        d.v15_payload = std::move(payload);
        std::vector<uint8_t> out;
        EXPECT_EQ(Bion::encode(d, out), Bion::Status::Ok);
        return out;
    };
    const std::vector<uint8_t> legacy =
        reencode(std::vector<uint8_t>(doc.v15_payload.begin(), doc.v15_payload.begin() + static_cast<std::ptrdiff_t>(tail)));
    BioCuratorBrain old(3);
    ASSERT_TRUE(old.decodeImage(legacy.data(), legacy.size(), st));
    EXPECT_EQ(st, LoadStatus::LoadedV15);
    EXPECT_EQ(old.tickCount(), a.tickCount());
    EXPECT_EQ(old.readoutWindowMs(), 0.0);
    for (uint32_t n = 0; n < kCuratorNeurons; ++n) EXPECT_EQ(old.windowSpikes(n), 0u);
    for (uint32_t bit = 0; bit < kCuratorFlagBits; ++bit) EXPECT_EQ(old.flagHoldMs(bit), 0.0);
    const CuratorStepResult ro = old.stepSync(kSubMs, scaleScenario(2));
    EXPECT_NEAR(old.readoutWindowMs(), kSubMs, 1e-9);
    EXPECT_TRUE(std::isfinite(ro.mean_firing_rate_hz));
    EXPECT_LE(ro.max_conservation_err, 1e-9);
    EXPECT_FALSE(old.engine().hasNonFinite());
    // The legacy state re-encodes with the tail, which round-trips bit-exactly.
    {
        const std::vector<uint8_t> up = imageOf(old);
        Bion::BionDocument d;
        ASSERT_EQ(Bion::decode(up.data(), up.size(), d), Bion::Status::Ok);
        ASSERT_GT(d.v15_payload.size(), kWinTailBytes);
        EXPECT_EQ(Bion::readU32LE(d.v15_payload.data() + d.v15_payload.size() - kWinTailBytes), 0x31575243u);
        BioCuratorBrain again(4);
        ASSERT_TRUE(again.decodeImage(up.data(), up.size(), st));
        EXPECT_EQ(imageOf(again), up);
    }

    // 5. A present tail is validated strictly; every reject leaves the loaded state untouched.
    const std::vector<uint8_t> before = imageOf(c);
    auto expectRejected = [&](std::vector<uint8_t> payload, const char* what) {
        const std::vector<uint8_t> bad = reencode(std::move(payload));
        EXPECT_FALSE(c.decodeImage(bad.data(), bad.size(), st)) << what;
        EXPECT_EQ(imageOf(c), before) << what;
    };
    std::vector<uint8_t> p = doc.v15_payload;
    p[tail] ^= 0x01u;
    expectRejected(p, "bad magic");
    p = doc.v15_payload;
    p.resize(tail + 4u);
    expectRejected(p, "tail cut after its magic");
    p = doc.v15_payload;
    p.pop_back();
    expectRejected(p, "tail cut inside the spike bins");
    p = doc.v15_payload;
    p.push_back(0u);
    expectRejected(p, "trailing byte after the tail");
    p = doc.v15_payload;
    Bion::writeF64LE(p.data() + tail + 4u, kCuratorTick_ms + 1.0);
    expectRejected(p, "flag hold above 200 ms");
    p = doc.v15_payload;
    Bion::writeF64LE(p.data() + tail + 12u, std::nan(""));
    expectRejected(p, "NaN flag hold");
    p = doc.v15_payload;
    Bion::writeU32LE(p.data() + tail + 4u + 8u * kCuratorFlagBits, kCuratorReadoutBins);
    expectRejected(p, "window head out of range");
    p = doc.v15_payload;
    Bion::writeF64LE(p.data() + tail + 8u + 8u * kCuratorFlagBits, -0.5);
    expectRejected(p, "negative head-bin time");
    p = doc.v15_payload;
    Bion::writeF64LE(p.data() + tail + 16u + 8u * kCuratorFlagBits, kCuratorTick_ms + 0.05);
    expectRejected(p, "window longer than 200 ms");
    p = doc.v15_payload;
    Bion::writeF64LE(p.data() + tail + 8u + 8u * kCuratorFlagBits, kCuratorReadoutBin_ms + 0.1 + 1e-6);
    expectRejected(p, "head bin longer than 5 ms + the largest dtFast");
    p = doc.v15_payload;
    Bion::writeF64LE(p.data() + tail + 8u + 8u * kCuratorFlagBits, 3.0);
    Bion::writeF64LE(p.data() + tail + 16u + 8u * kCuratorFlagBits, 2.0);
    expectRejected(p, "head bin longer than the window");
    // A head bin one 0.1 ms step (the setDtFast ceiling) past 5 ms is a valid state.
    p = doc.v15_payload;
    Bion::writeF64LE(p.data() + tail + 8u + 8u * kCuratorFlagBits, kCuratorReadoutBin_ms + 0.099);
    Bion::writeF64LE(p.data() + tail + 16u + 8u * kCuratorFlagBits, kCuratorTick_ms);
    const std::vector<uint8_t> coarse = reencode(p);
    EXPECT_TRUE(c.decodeImage(coarse.data(), coarse.size(), st));
    // Unchanged payload: accepted.
    const std::vector<uint8_t> same = reencode(doc.v15_payload);
    EXPECT_TRUE(c.decodeImage(same.data(), same.size(), st));
    EXPECT_EQ(imageOf(c), img);
}

TEST(Stage2, FlagHold_ExpiresMidCall_SplitsLikeShorterCalls) {
    const auto expectSameState = [](const BioCuratorBrain& a, const BioCuratorBrain& b) {
        EXPECT_EQ(a.engine().rngState(), b.engine().rngState());
        EXPECT_EQ(a.engine().fastStepCounter(), b.engine().fastStepCounter());
        EXPECT_EQ(windowOf(a), windowOf(b));
        for (uint32_t bit = 0; bit < kCuratorFlagBits; ++bit) EXPECT_EQ(a.flagHoldMs(bit), b.flagHoldMs(bit)) << "bit " << bit;
        const double ea = a.conservationErrorNow(), eb = b.conservationErrorNow();
        EXPECT_EQ(std::memcmp(&ea, &eb, sizeof(double)), 0);
    };
    const CuratorInput reward = scaleScenario(0);   // REWARD on a skill shot
    const CuratorInput calm = scaleScenario(3);     // no flags
    CuratorInput lost = calm;
    lost.flags = CURATOR_FLAG_LIFE_LOST;

    // 1. Watchdog recovery 25 ms -> 200 ms: the REWARD hold armed by the 25 ms call runs out 175 ms into
    //    the 200 ms call, which then continues without it, exactly like 25 + 175 + 25 ms.
    {
        SCOPED_TRACE("25 -> 200 ms recovery");
        BioCuratorBrain a, b;
        a.stepSync(kCuratorTick_ms, calm);
        b.stepSync(kCuratorTick_ms, calm);
        a.stepSync(25.0, reward);
        b.stepSync(25.0, reward);
        EXPECT_DOUBLE_EQ(a.flagHoldMs(0), 175.0);
        CuratorStepResult ra{};
        {
            AllocWindow w;
            ra = a.stepSync(kCuratorTick_ms, calm);
            EXPECT_EQ(w.count(), 0u) << "heap allocation in a split call";
        }
        b.stepSync(175.0, calm);
        EXPECT_EQ(b.flagHoldMs(0), 0.0);
        const CuratorStepResult rb = b.stepSync(25.0, calm);
        expectSameState(a, b);
        expectSameReadout(ra, rb);
    }
    // 2. A call longer than the hold (300 ms) equals 200 ms with the flags + 100 ms without.
    {
        SCOPED_TRACE("300 ms call");
        BioCuratorBrain a, b;
        const CuratorInput cleared = scaleScenario(4);   // STAGE_CLEARED | REWARD
        const CuratorStepResult ra = a.stepSync(300.0, cleared);
        b.stepSync(kCuratorTick_ms, cleared);
        CuratorInput rest = cleared;
        rest.flags = 0u;
        const CuratorStepResult rb = b.stepSync(100.0, rest);
        expectSameState(a, b);
        expectSameReadout(ra, rb);
    }
    // 3. Two holds running out at different times inside one 400 ms call: split at both expiries.
    {
        SCOPED_TRACE("two expiries");
        BioCuratorBrain a, b;
        for (BioCuratorBrain* x : {&a, &b}) {
            x->stepSync(50.0, lost);     // LIFE_LOST: 150 ms left
            x->stepSync(50.0, reward);   // REWARD: 150 ms left, LIFE_LOST: 100 ms left
        }
        EXPECT_DOUBLE_EQ(a.flagHoldMs(3), 100.0);
        EXPECT_DOUBLE_EQ(a.flagHoldMs(0), 150.0);
        const CuratorStepResult ra = a.stepSync(400.0, calm);
        b.stepSync(100.0, calm);
        b.stepSync(50.0, calm);
        const CuratorStepResult rb = b.stepSync(250.0, calm);
        expectSameState(a, b);
        expectSameReadout(ra, rb);
    }
    // 4. A call too short for one fast step (0, NaN, 0.02 ms) never drains a hold; it only arms new ones.
    {
        BioCuratorBrain a;
        a.stepSync(25.0, reward);
        const uint64_t fast0 = a.engine().fastStepCounter();
        for (const double ms : {0.0, std::nan(""), 0.02, -5.0}) {
            a.stepSync(ms, calm);
            EXPECT_DOUBLE_EQ(a.flagHoldMs(0), 175.0) << ms << " ms";
        }
        a.stepSync(0.0, lost);
        EXPECT_EQ(a.flagHoldMs(3), kCuratorFlagHold_ms);
        EXPECT_DOUBLE_EQ(a.flagHoldMs(0), 175.0);
        EXPECT_EQ(a.engine().fastStepCounter(), fast0);
    }
}

// =============================================================================================
// 9. Tick benchmark
// =============================================================================================
TEST(Perf, Curator_24N_72S_216Syn_200msTick) {
#ifndef NDEBUG
    GTEST_SKIP() << "Debug build: timing assertions are skipped (unoptimised code).";
#else
    constexpr double kTarget_ms = 30.0;
#if defined(__i386__) || defined(_M_IX86)
    const char* const kArch = "32-bit x86";
    double ceiling_ms = 1000.0;
#else
    const char* const kArch = "64-bit";
    double ceiling_ms = 250.0;
#endif
    const char* ceiling_source = "default";
    if (const char* env = std::getenv("BIOCORE_PERF_CEILING_MS")) {
        char* end = nullptr;
        const double v = std::strtod(env, &end);
        if (end != env && *end == '\0' && std::isfinite(v) && v >= 0.0) {
            ceiling_ms = v;
            ceiling_source = "BIOCORE_PERF_CEILING_MS";
        } else {
            std::printf("[perf] ignoring invalid BIOCORE_PERF_CEILING_MS='%s'\n", env);
        }
    }
    BioCuratorBrain b;
    b.stepSync(kCuratorTick_ms, playInput(0));   // warm-up tick (gate tables, caches)
    constexpr int kTicks = 10;
    uint32_t spikes = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int t = 0; t < kTicks; ++t) spikes += b.stepSync(kCuratorTick_ms, playInput(t + 1)).total_spikes;
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count() / kTicks;
    std::printf("[perf] Curator 24N/72S/%zuSyn, 200 ms tick (4000 steps at 0.05 ms): %.2f ms/tick (%.2f us/step, "
                "target %.0f ms), %u spikes in %d ticks\n", b.activeSynapses(), ms, ms * 1000.0 / 4000.0, kTarget_ms,
                spikes, kTicks);
    std::printf("[perf] ceiling %.0f ms (%s, %s)\n", ceiling_ms, kArch, ceiling_source);
    EXPECT_GT(spikes, 0u);
    if (ceiling_ms > 0.0) EXPECT_LE(ms, ceiling_ms);
#endif
}
