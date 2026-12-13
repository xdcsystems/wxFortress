// BioCore - BioBlueprints.cpp: the 11 Stage 1 cell types, ported and cleaned from the
// BioNeuronStudio calibrated neuron library (Human namespace).
//
// Compartments per cell (see BlueprintPlacement): soma (sphere), optional lumped dendrite
// (cylinder), optional AIS (SEG_TYPE_NEURITE, ~1 um radius), optional axon/bouton segment
// (SEG_TYPE_BOUTON cylinder). Ionotropic receptors (AMPA / NMDA / GABAA) are bound to
// synapses and are therefore not part of a cell blueprint; G-protein coupled receptors that
// act on the soma (D1, D2, 5-HT1A) and their cascade are.
//
// Upstream mechanism -> Stage 1 substitution table
//   MOD_AXON_NAV12 on soma         -> MOD_AXON_NAV16 (never NAV12 on a soma; none at all for
//                                     Serotonergic_Raphe, Nav only in AIS / axon)
//   MOD_AXON_NAV12 in AIS          -> MOD_AXON_NAV16, density clamped to 110..300 /um^2
//   MOD_AXON_NAV12 on distal axon  -> kept (NAV12, low density) on the bouton segment
//   MOD_HCN1 / MOD_HCN4            -> MOD_HCN2 (HCN4 merged into the single HCN2 entry)
//   MOD_KV_DELAYED_RECTIFIER       -> MOD_KV21 (Kv2.1); striatal FS: MOD_KV31 (Kv3.1b)
//   MOD_KV34 (Kv3.4, Basket)       -> merged into MOD_KV31 (one entry per type per segment)
//   MOD_KV12 (AIS)                 -> merged into MOD_KV11
//   MOD_KNA_CHANNEL                -> MOD_KNA_KCNT1
//   MOD_CAV23 (R-type)             -> MOD_CAV21
//   MOD_PIR_TTYPE_CALCIUM / CAV33  -> MOD_CAV31 (Cav3.1 T-type; Stage 1 has no Cav3.3)
//   MOD_NAP_CHANNEL                -> dropped (no Stage 1 NaP; Nav16 + NALCN + HCN2 remain)
//   MOD_NT_RECEPTOR_GABAB / GLYCINE and ionotropic AMPA/NMDA/GABAA -> not part of a cell
//   Myelination / branching counts -> dropped (one lumped dendrite, one axon segment)
// Additions that upstream did not list: MOD_NB_SOMA_ATP (every compartment), MOD_IONOTROPIC_CL Cl- leak, MOD_CAV21 on the bouton (the
// presynaptic Ca2+ source), MOD_CAMP_PKA + MOD_PP1_INHIBITOR_DARPP32 on MSN somata (D1 / D2
// cascade partners), MOD_NALCN (every compartment except the AIS) for every cell.
//
// Blueprint bug fixes (audited upstream defects)
//   #1 single homeostasis block per cell, MOD_CA_LEAK 0.001 -> addHomeostasis()
//   #2 no MOD_AXON_NAV12 on a soma -> addMechanism() guard + Serotonergic_Raphe template
//   #3 each mechanism type at most once per segment -> addMechanism() guard
//   #4 no NALCN in the AIS; AIS Nav density clamped to 110..300 -> addMechanism() guard
#include "BioCore/BioBlueprints.hpp"
#include "BioCore/BioEngine.hpp"
#include "BioCore/BioModifiers.hpp"

#include <array>
#include <cmath>
#include <cstddef>

namespace BioCore {

namespace {

// ---- Named densities (upstream library units) ------------------------------------------------
// Homeostasis (Blueprint bug #1: one block, CA_LEAK is always 0.001).
// Calibrated rest set (BioModifiers Defaults): fluxes balance at the BioUnits resting
// concentrations at -68 mV and scale with membrane area, so the fixed point is geometry-free.
// Blueprint bug #1 fixed: exactly one homeostasis block; the Ca2+ leak keeps the single low
// upstream value (0.001 in upstream units == Defaults::kCaLeakDensity in BioCore units),
// never the duplicated 0.08 block.
constexpr double kDensPumpNaK       = Defaults::kNakDensity;
constexpr double kDensK2pSoma       = Defaults::kK2pDensity;
constexpr double kDensK2pVta        = Defaults::kK2pDensity;
constexpr double kDensK2pAis        = Defaults::kK2pDensity;
constexpr double kDensNalcnBase     = Defaults::kNalcnDensity;
constexpr double kDensNalcnDa       = Defaults::kNalcnDensity;
constexpr double kDensNalcnRaphe    = Defaults::kNalcnDensity;
constexpr double kDensPmca          = Defaults::kPmcaDensity;
constexpr double kDensNcx           = Defaults::kNcxDensity;
constexpr double kDensKcc2          = Defaults::kKcc2Density;
constexpr double kDensClLeak        = Defaults::kClLeakDensity;
constexpr double kDensCaLeak        = Defaults::kCaLeakDensity;
constexpr double kDensCaBuffer      = Defaults::kCaBufferTotal_mM;
constexpr double kDensNbSomaAtp     = Defaults::kAtpSynthRate_per_s;

// Axon initial segment (Kole & Stuart 2012; clamped through clampAisNavDensity()).
constexpr double kDensAisNavUpstream = 500.0;   // upstream addAIS() default, clamped to 300
constexpr double kDensAisKv11        = 9.0;
constexpr double kDensAisKv7         = 7.0;
constexpr double kAisLengthLong_um   = 40.0;
constexpr double kAisLengthShort_um  = 30.0;
constexpr double kAisRadius_um       = 1.0;

// Distal axon / bouton segment.
constexpr double kDensAxonNav12      = 1.0;
constexpr double kDensAxonKv7        = 0.3;
constexpr double kDensBoutonCav21    = 0.5;

// Somatic Nav (Nav1.6 substitution for the upstream Nav1.2 soma entry).
constexpr double kDensSomaNav        = 15.6;
constexpr double kDensSomaNavBasket  = 23.4;
constexpr double kDensSomaNavFs      = 28.1;

// G-protein cascade partners on MSN somata.
constexpr double kDensGpcr           = 1.0;
constexpr double kDensCampPka        = 1.0;
constexpr double kDensDarpp32        = 1.0;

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

#define BIO_COUNT(a) (sizeof(a) / sizeof((a)[0]))

// ---- Per-cell mechanism lists ------------------------------------------------------------------
// Pyramidal_L5_thick: bursting thick-tufted projection neuron (HCN1 -> HCN2, KvDR -> Kv2.1,
// KNA -> KCNT1). Apical dendrite carries Nav1.2, Ca-L/Cav1.3, SK, HCN2, Kv4.2 and Cav2.1
// (upstream R-type Cav2.3 substitution).
constexpr ModSpec kL5SomaMods[] = {
    {MOD_AXON_NAV16, kDensSomaNav}, {MOD_CAV13, 0.3}, {MOD_KV7_MCURRENT, 0.6},
    {MOD_SK_CHANNEL, 0.2}, {MOD_BK_CHANNEL, 0.1}, {MOD_KV42, 0.3}, {MOD_HCN2, 0.03},
    {MOD_KNA_KCNT1, 0.2}, {MOD_KV21, 0.4}, {MOD_CA_L_TYPE, 0.3}};
constexpr ModSpec kL5DendMods[] = {
    {MOD_AXON_NAV12, 1.56}, {MOD_CAV13, 0.2}, {MOD_SK_CHANNEL, 0.1}, {MOD_HCN2, 0.08},
    {MOD_CA_L_TYPE, 0.15}, {MOD_KV42, 0.15}, {MOD_CAV21, 0.15}};
constexpr ModSpec kL5AxonMods[] = {{MOD_AXON_NAV12, kDensAxonNav12}, {MOD_KV7_MCURRENT, kDensAxonKv7},
                                   {MOD_CAV21, kDensBoutonCav21}};

// Pyramidal_L2_3 (derived upstream from L5_thin <- L5_thick; the duplicated 0.08 homeostasis
// blocks of the derivation chain are gone, Blueprint bug #1).
constexpr ModSpec kL23SomaMods[] = {
    {MOD_AXON_NAV16, kDensSomaNav}, {MOD_CAV13, 0.3}, {MOD_KV7_MCURRENT, 0.6},
    {MOD_SK_CHANNEL, 0.2}, {MOD_BK_CHANNEL, 0.1}, {MOD_KV42, 0.3}, {MOD_HCN2, 0.03},
    {MOD_KNA_KCNT1, 0.2}, {MOD_KV21, 0.3}, {MOD_CA_L_TYPE, 0.3}};

// Basket_PV: fast spiking; Kv3.4 merged into Kv3.1.
constexpr ModSpec kBasketSomaMods[] = {{MOD_AXON_NAV16, kDensSomaNavBasket}, {MOD_KV31, 0.8}};
constexpr ModSpec kBasketDendMods[] = {{MOD_KV42, 0.15}};
constexpr ModSpec kInterAxonMods[] = {{MOD_AXON_NAV12, kDensAxonNav12}, {MOD_CAV21, kDensBoutonCav21}};

// FS_Striatal: Kv3.1b replaces the upstream delayed rectifier.
constexpr ModSpec kFsSomaMods[] = {{MOD_AXON_NAV16, kDensSomaNavFs}, {MOD_KV42, 0.9}, {MOD_KV31, 0.6}};

// MSN_D1 / MSN_D2.
constexpr ModSpec kMsnD1SomaMods[] = {
    {MOD_AXON_NAV16, kDensSomaNav}, {MOD_KIR_CHANNEL, 0.058}, {MOD_KV7_MCURRENT, 0.5},
    {MOD_SK_CHANNEL, 0.1}, {MOD_KV21, 0.3}, {MOD_CA_L_TYPE, 0.2},
    {MOD_NT_RECEPTOR_D1, kDensGpcr}, {MOD_CAMP_PKA, kDensCampPka},
    {MOD_PP1_INHIBITOR_DARPP32, kDensDarpp32}};
// MSN_D2 is derived from MSN_D1: only the dopamine receptor differs.
constexpr ModSpec kMsnD2SomaMods[] = {
    {MOD_AXON_NAV16, kDensSomaNav}, {MOD_KIR_CHANNEL, 0.058}, {MOD_KV7_MCURRENT, 0.5},
    {MOD_SK_CHANNEL, 0.1}, {MOD_KV21, 0.3}, {MOD_CA_L_TYPE, 0.2},
    {MOD_NT_RECEPTOR_D2, kDensGpcr}, {MOD_CAMP_PKA, kDensCampPka},
    {MOD_PP1_INHIBITOR_DARPP32, kDensDarpp32}};
constexpr ModSpec kMsnDendMods[] = {{MOD_KIR_CHANNEL, 0.03}, {MOD_CA_L_TYPE, 0.15}, {MOD_KV42, 0.15}};

// Dopaminergic_SNc: pacemaker; HCN4 merged into HCN2 (0.2 + 0.1), NaP dropped.
constexpr ModSpec kSncSomaMods[] = {
    {MOD_AXON_NAV16, kDensSomaNav}, {MOD_CAV13, 0.5}, {MOD_SK_CHANNEL, 0.3}, {MOD_KV42, 0.2},
    {MOD_HCN2, 0.3}, {MOD_KV21, 0.3}, {MOD_CA_L_TYPE, 0.35}, {MOD_KNA_KCNT1, 0.2},
    {MOD_CAV31, 0.2}, {MOD_NT_RECEPTOR_D2, kDensGpcr}};
constexpr ModSpec kSncDendMods[] = {{MOD_CAV13, 0.3}, {MOD_HCN2, 0.1}, {MOD_CA_L_TYPE, 0.15}, {MOD_KV42, 0.15}};

// VTA_Dopamine.
constexpr ModSpec kVtaSomaMods[] = {
    {MOD_AXON_NAV16, kDensSomaNav}, {MOD_HCN2, 0.4}, {MOD_CAV13, 0.2}, {MOD_SK_CHANNEL, 0.15},
    {MOD_KV21, 0.3}, {MOD_CA_L_TYPE, 0.3}, {MOD_CAV31, 0.2}, {MOD_NT_RECEPTOR_D2, kDensGpcr}};
constexpr ModSpec kVtaDendMods[] = {{MOD_CAV13, 0.15}, {MOD_HCN2, 0.1}, {MOD_CA_L_TYPE, 0.15}};

// Serotonergic_Raphe. Blueprint bug #2 fixed: NO Nav of any kind on the soma (the upstream
// DorsalRaphe blueprint put NAV12 = 500 on the soma). Nav lives only in the AIS / axon.
constexpr ModSpec kRapheSomaMods[] = {
    {MOD_SK_CHANNEL, 0.25}, {MOD_KV21, 1.0}, {MOD_CA_L_TYPE, 0.82}, {MOD_HCN2, 1.25},
    {MOD_CAV31, 0.3}, {MOD_KV42, 2.0}, {MOD_KV7_MCURRENT, 0.3}, {MOD_BK_CHANNEL, 0.1},
    {MOD_NT_RECEPTOR_5HT1A, kDensGpcr}};
constexpr ModSpec kRapheDendMods[] = {{MOD_CAV13, 0.15}, {MOD_HCN2, 0.1}, {MOD_CA_L_TYPE, 0.15}, {MOD_KV42, 0.15}};

// Thalamocortical. Blueprint bug #3 fixed: upstream listed HCN2 twice on the soma (0.3 + 0.3);
// it is present exactly once.
constexpr ModSpec kTcSomaMods[] = {
    {MOD_AXON_NAV16, kDensSomaNav}, {MOD_CAV31, 2.7}, {MOD_HCN2, 0.3}, {MOD_SK_CHANNEL, 0.15},
    {MOD_KV21, 0.3}};
constexpr ModSpec kTcDendMods[] = {{MOD_CAV13, 0.15}, {MOD_HCN2, 0.1}};

// ThalamicReticular: Cav3.3 -> Cav3.1 (single T-type entry).
constexpr ModSpec kTrnSomaMods[] = {
    {MOD_AXON_NAV16, kDensSomaNav}, {MOD_CAV31, 0.73}, {MOD_SK_CHANNEL, 0.2}, {MOD_KV42, 0.3},
    {MOD_KV21, 0.3}};

constexpr Template kTemplates[kCellTypeCount] = {
    // Pyramidal_L5_thick: soma r 12, apical dendrite 30 um x 8, axon seg 50 um r 0.8
    {"Pyramidal_L5_thick", 12.0, kL5SomaMods, BIO_COUNT(kL5SomaMods), kDensK2pSoma, kDensNalcnBase,
     240.0, 2.0, {0.0, 0.9, 0.1}, kL5DendMods, BIO_COUNT(kL5DendMods),
     {0.0, -0.05, -1.0}, kAisLengthLong_um, 50.0, 0.8, kL5AxonMods, BIO_COUNT(kL5AxonMods)},
    // Pyramidal_L2_3: soma r 8, apical dendrite 30 um x 6 r 1.2
    {"Pyramidal_L2_3", 8.0, kL23SomaMods, BIO_COUNT(kL23SomaMods), kDensK2pSoma, kDensNalcnBase,
     180.0, 1.2, {0.0, 0.9, 0.1}, kL5DendMods, BIO_COUNT(kL5DendMods),
     {0.0, -0.05, -1.0}, kAisLengthLong_um, 50.0, 0.8, kL5AxonMods, BIO_COUNT(kL5AxonMods)},
    // Basket_PV
    {"Basket_PV", 7.0, kBasketSomaMods, BIO_COUNT(kBasketSomaMods), kDensK2pSoma, kDensNalcnBase,
     90.0, 0.8, {0.0, 1.0, 0.0}, kBasketDendMods, BIO_COUNT(kBasketDendMods),
     {0.0, 0.0, -1.0}, kAisLengthShort_um, 15.0, 0.5, kInterAxonMods, BIO_COUNT(kInterAxonMods)},
    // FS_Striatal
    {"FS_Striatal", 8.0, kFsSomaMods, BIO_COUNT(kFsSomaMods), kDensK2pSoma, kDensNalcnBase,
     100.0, 0.8, {0.0, 1.0, 0.0}, kBasketDendMods, BIO_COUNT(kBasketDendMods),
     {0.0, 0.0, -1.0}, kAisLengthShort_um, 12.0, 0.4, kInterAxonMods, BIO_COUNT(kInterAxonMods)},
    // MSN_D1
    {"MSN_D1", 7.0, kMsnD1SomaMods, BIO_COUNT(kMsnD1SomaMods), kDensK2pSoma, kDensNalcnBase,
     150.0, 0.6, {0.0, 1.0, 0.0}, kMsnDendMods, BIO_COUNT(kMsnDendMods),
     {0.0, -0.2, -1.0}, kAisLengthShort_um, 40.0, 0.5, kInterAxonMods, BIO_COUNT(kInterAxonMods)},
    // MSN_D2 (derived from MSN_D1)
    {"MSN_D2", 7.0, kMsnD2SomaMods, BIO_COUNT(kMsnD2SomaMods), kDensK2pSoma, kDensNalcnBase,
     150.0, 0.6, {0.0, 1.0, 0.0}, kMsnDendMods, BIO_COUNT(kMsnDendMods),
     {0.0, -0.2, -1.0}, kAisLengthShort_um, 40.0, 0.5, kInterAxonMods, BIO_COUNT(kInterAxonMods)},
    // Dopaminergic_SNc
    {"Dopaminergic_SNc", 15.0, kSncSomaMods, BIO_COUNT(kSncSomaMods), kDensK2pSoma, kDensNalcnDa,
     160.0, 1.2, {0.0, 1.0, 0.0}, kSncDendMods, BIO_COUNT(kSncDendMods),
     {0.0, 0.0, -1.0}, kAisLengthLong_um, 80.0, 0.6, kInterAxonMods, BIO_COUNT(kInterAxonMods)},
    // VTA_Dopamine
    {"VTA_Dopamine", 8.0, kVtaSomaMods, BIO_COUNT(kVtaSomaMods), kDensK2pVta, kDensNalcnDa,
     90.0, 1.2, {0.0, 1.0, 0.0}, kVtaDendMods, BIO_COUNT(kVtaDendMods),
     {0.0, -1.0, 0.0}, kAisLengthShort_um, 50.0, 0.4, kInterAxonMods, BIO_COUNT(kInterAxonMods)},
    // Serotonergic_Raphe
    {"Serotonergic_Raphe", 10.0, kRapheSomaMods, BIO_COUNT(kRapheSomaMods), kDensK2pSoma, kDensNalcnRaphe,
     75.0, 0.8, {0.0, 1.0, 0.0}, kRapheDendMods, BIO_COUNT(kRapheDendMods),
     {0.0, 0.7, 0.1}, kAisLengthShort_um, 70.0, 0.5, kInterAxonMods, BIO_COUNT(kInterAxonMods)},
    // Thalamocortical
    {"Thalamocortical", 10.0, kTcSomaMods, BIO_COUNT(kTcSomaMods), kDensK2pSoma, kDensNalcnBase,
     120.0, 1.0, {0.0, 1.0, 0.0}, kTcDendMods, BIO_COUNT(kTcDendMods),
     {0.0, 0.8, 0.5}, kAisLengthLong_um, 50.0, 0.6, kInterAxonMods, BIO_COUNT(kInterAxonMods)},
    // ThalamicReticular
    {"ThalamicReticular", 8.0, kTrnSomaMods, BIO_COUNT(kTrnSomaMods), kDensK2pSoma, kDensNalcnBase,
     75.0, 0.8, {0.0, 1.0, 0.0}, kBasketDendMods, BIO_COUNT(kBasketDendMods),
     {0.0, -0.1, -1.0}, kAisLengthShort_um, 30.0, 0.4, kInterAxonMods, BIO_COUNT(kInterAxonMods)},
};

#undef BIO_COUNT

// ---- Construction helpers ----------------------------------------------------------------------
enum class Kind : uint8_t { Soma, Dendrite, Ais, Axon };

// One compartment under construction. `used` records which mechanism types are already on the
// segment, so each type is added at most once (Blueprint bug #3, structural guarantee).
struct Comp {
    uint32_t seg = kInvalidIndex;
    Kind kind = Kind::Soma;
    std::array<bool, kModTableSize> used{};
};

bool isNav(uint8_t type) noexcept {
    return type == MOD_AXON_NAV16 || type == MOD_AXON_NAV12 || type == MOD_NAV11;
}

// Adds one mechanism with its default state. All guards for blueprint bugs #2, #3, #4 live here.
void addMechanism(BioEngine& engine, Comp& c, uint8_t type, double density) {
    if (c.seg == kInvalidIndex || !isStage1Mechanism(type)) return;
    if (!(density > 0.0)) return;                                     // no dead zero-density modifiers
    if (c.used[type]) return;                                         // Blueprint bug #3 fixed
    if (c.kind == Kind::Soma && type == MOD_AXON_NAV12) return;       // Blueprint bug #2 fixed
    if (c.kind == Kind::Ais && type == MOD_NALCN) return;            // Blueprint bug #4 fixed
    if (c.kind == Kind::Ais && isNav(type)) density = clampAisNavDensity(density);  // bug #4 fixed
    std::array<double, kMaxStateVars> st{};
    initModifierState(type, st.data());
    const uint32_t idx = engine.addModifier(c.seg, type, density,
                                            {st[0], st[1], st[2], st[3], st[4], st[5], st[6], st[7]});
    if (idx != kInvalidIndex) c.used[type] = true;
}

// Blueprint bug #1 fixed: the ONE homeostasis block of a compartment. CA_LEAK is always 0.001;
// there is no second block anywhere, and addMechanism() refuses duplicates anyway.
void addHomeostasis(BioEngine& engine, Comp& c, double k2p_density, double nalcn_density) {
    // Blueprint bug #1 fixed: single homeostasis block per compartment.
    addMechanism(engine, c, MOD_PUMP_NAK, kDensPumpNaK);
    addMechanism(engine, c, MOD_K2P_LEAK, k2p_density);
    addMechanism(engine, c, MOD_PMCA, kDensPmca);
    addMechanism(engine, c, MOD_NCX, kDensNcx);
    addMechanism(engine, c, MOD_KCC2, kDensKcc2);
    addMechanism(engine, c, MOD_IONOTROPIC_CL, kDensClLeak);
    addMechanism(engine, c, MOD_CA_LEAK, kDensCaLeak);
    addMechanism(engine, c, MOD_CA_BUFFER, kDensCaBuffer);
    // ATP is per compartment (not shared), so every pumped compartment synthesises its own.
    addMechanism(engine, c, MOD_NB_SOMA_ATP, kDensNbSomaAtp);
    // Blueprint bug #4: NALCN never in the AIS (addMechanism() also rejects it there).
    if (c.kind != Kind::Ais) addMechanism(engine, c, MOD_NALCN, nalcn_density);
}

void addList(BioEngine& engine, Comp& c, const ModSpec* mods, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) addMechanism(engine, c, mods[i].type, mods[i].density);
}

Vec3 unit(const DirSpec& d) noexcept {
    const double n = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (!(n > 0.0)) return Vec3{0.0, 1.0, 0.0};
    return Vec3{d.x / n, d.y / n, d.z / n};
}

Vec3 offset(const Vec3& origin, const Vec3& dir, double dist) noexcept {
    return Vec3{origin.x + dir.x * dist, origin.y + dir.y * dist, origin.z + dir.z * dist};
}

uint32_t addSeg(BioEngine& engine, uint32_t neuron, uint8_t seg_type, double length, double radius,
                const Vec3& pos, const Vec3& dir, double v_init) {
    SegmentSpec spec;
    spec.segment_type = seg_type;
    spec.length_um = length;
    spec.radius_um = radius;
    spec.position = pos;
    spec.direction = dir;
    spec.V_init_mV = v_init;
    return engine.addSegment(neuron, spec);
}

} // namespace

const char* cellTypeName(CellType type) noexcept {
    const std::size_t i = static_cast<std::size_t>(type);
    if (i >= static_cast<std::size_t>(kCellTypeCount)) return "unknown";
    return kTemplates[i].name;
}

BuiltCell buildCell(BioEngine& engine, CellType type, const BlueprintPlacement& placement) {
    BuiltCell built;
    const std::size_t ti = static_cast<std::size_t>(type);
    if (engine.finalized() || ti >= static_cast<std::size_t>(kCellTypeCount)) return built;
    if (!std::isfinite(placement.V_init_mV)) return built;
    const Template& t = kTemplates[ti];
    const double v = placement.V_init_mV;

    const uint32_t neuron = engine.addNeuron(static_cast<uint8_t>(ti));
    if (neuron == kInvalidIndex) return built;
    built.neuron = neuron;

    const Vec3 dend_dir = unit(t.dend_dir);
    const Vec3 axon_dir = unit(t.axon_dir);
    const Vec3 origin = placement.origin;

    // Soma (sphere).
    Comp soma;
    soma.kind = Kind::Soma;
    soma.seg = addSeg(engine, neuron, SEG_TYPE_SOMA, 0.0, t.soma_radius_um, origin, dend_dir, v);
    if (soma.seg == kInvalidIndex) return built;
    built.soma = soma.seg;
    addList(engine, soma, t.soma_mods, t.n_soma_mods);
    addHomeostasis(engine, soma, t.k2p_soma, t.nalcn_soma);

    // Lumped dendrite.
    if (placement.with_dendrite) {
        Comp dend;
        dend.kind = Kind::Dendrite;
        dend.seg = addSeg(engine, neuron, SEG_TYPE_NEURITE, t.dend_length_um, t.dend_radius_um,
                          offset(origin, dend_dir, t.soma_radius_um), dend_dir, v);
        if (dend.seg != kInvalidIndex) {
            built.dendrite = dend.seg;
            addList(engine, dend, t.dend_mods, t.n_dend_mods);
            addHomeostasis(engine, dend, t.k2p_soma, t.nalcn_soma);
            engine.connect(soma.seg, dend.seg);
        }
    }

    uint32_t axon_parent = soma.seg;
    Vec3 axon_start = offset(origin, axon_dir, t.soma_radius_um);

    // Axon initial segment: dense Nav (clamped), Kv1.1, Kv7, K2P. Never NALCN.
    if (placement.with_ais) {
        Comp ais;
        ais.kind = Kind::Ais;
        ais.seg = addSeg(engine, neuron, SEG_TYPE_NEURITE, t.ais_length_um, kAisRadius_um, axon_start,
                         axon_dir, v);
        if (ais.seg != kInvalidIndex) {
            built.ais = ais.seg;
            addMechanism(engine, ais, MOD_AXON_NAV16, clampAisNavDensity(kDensAisNavUpstream));
            addMechanism(engine, ais, MOD_KV11, kDensAisKv11);
            addMechanism(engine, ais, MOD_KV7_MCURRENT, kDensAisKv7);
            addHomeostasis(engine, ais, kDensK2pAis, 0.0);
            engine.connect(soma.seg, ais.seg);
            axon_parent = ais.seg;
            axon_start = offset(axon_start, axon_dir, t.ais_length_um);
        }
    }

    // Distal axon / bouton segment.
    if (placement.with_axon_bouton) {
        Comp axon;
        axon.kind = Kind::Axon;
        axon.seg = addSeg(engine, neuron, SEG_TYPE_BOUTON, t.axon_length_um, t.axon_radius_um,
                          axon_start, axon_dir, v);
        if (axon.seg != kInvalidIndex) {
            built.bouton = axon.seg;
            addList(engine, axon, t.axon_mods, t.n_axon_mods);
            // NALCN on every compartment except the AIS (calibrated soma density, see header).
            addHomeostasis(engine, axon, kDensK2pSoma, t.nalcn_soma);
            engine.connect(axon_parent, axon.seg);
        }
    }
    return built;
}

} // namespace BioCore
