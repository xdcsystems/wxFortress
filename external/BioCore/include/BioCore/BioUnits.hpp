// BioCore - multi-compartment biophysical core for wxFortress.
// Biophysical architecture adapted, re-implemented and bug-fixed from the MindCopy
// BioNeuronCore / BioNeuronStudio projects; see THIRD_PARTY_NOTICES.md for attribution.
//
// BioUnits.hpp: single source of truth for SI constants, unit conversions, resting
// ion concentrations, single-channel gammas and cascade constants. All values are double.
//
// Unit system used throughout BioCore:
//   voltage mV, time ms, current pA, conductance nS, capacitance pF,
//   length um, area um^2, volume um^3, concentration mM (== mol/m^3),
//   amount mM*um^3 (== 1e-18 mol), permeability um/ms, diffusion um^2/ms.
// Consistency: pA = nS * mV, pF / ms = nS, pA * ms = fC.
#pragma once

#include <cstdint>

namespace BioCore {

// ---------------------------------------------------------------------------
// Physical constants
// ---------------------------------------------------------------------------
inline constexpr double kFaradayLegacy    = 96485.0;      // C/mol (legacy SI profile)
inline constexpr double kGasConstLegacy   = 8.314;        // J/(mol*K) (legacy SI profile)
inline constexpr double kFaraday          = 96485.33212;  // C/mol (CODATA 2018, exact)
inline constexpr double kGasConst         = 8.314462618;  // J/(mol*K) (CODATA 2018, exact)
inline constexpr double kTemp37K          = 310.15;       // K
inline constexpr double kPi               = 3.14159265358979323846;

// Extracellular shell volume per segment, as a fraction of the intracellular volume.
inline constexpr double kExtraVolumeRatio = 0.25;

enum class BioConstantsProfile : uint8_t {
    CODATA2018 = 0,  // default: exact CODATA 2018 constants
    LegacySI   = 1   // F = 96485.0, R = 8.314: only for comparing with legacy SI oracles
};

struct BioConstants {
    double F;  // C/mol
    double R;  // J/(mol*K)
    double T;  // K

    // RT/F in mV
    constexpr double rtOverF_mV() const noexcept { return R * T / F * 1e3; }
};

constexpr BioConstants makeConstants(BioConstantsProfile profile,
                                     double temperature_K = kTemp37K) noexcept {
    return profile == BioConstantsProfile::LegacySI
        ? BioConstants{kFaradayLegacy, kGasConstLegacy, temperature_K}
        : BioConstants{kFaraday, kGasConst, temperature_K};
}

// ---------------------------------------------------------------------------
// Unit conversions (exact)
// ---------------------------------------------------------------------------
inline constexpr double kUm2ToCm2   = 1e-8;
inline constexpr double kMvToV      = 1e-3;
inline constexpr double kAToPa      = 1e12;
inline constexpr double kNaToA      = 1e-9;
inline constexpr double kUm3ToL     = 1e-15;
inline constexpr double kMmIsMolM3  = 1.0;
inline constexpr double kMmToUm     = 1e3;    // mM -> uM
inline constexpr double kUmToMm     = 1e-3;   // uM -> mM
inline constexpr double kPsToNs     = 1e-3;   // pS -> nS
inline constexpr double kCmPerSToUmPerMs = 10.0; // 1 cm/s = 1e4 um / 1e3 ms

// Charge (pA * ms = fC) to amount (mM * um^3) for valence z: n = Q * 1e3 / (z F).
inline constexpr double kFcToAmountScale = 1e3;

// Specific membrane capacitance: 1 uF/cm^2 = 0.01 pF/um^2.
inline constexpr double kSpecificCapacitance_pF_per_um2 = 0.01;
// Default axial resistivity (Ohm * cm).
inline constexpr double kAxialResistivity_OhmCm = 150.0;

// ---------------------------------------------------------------------------
// Resting ion concentrations (mM). Index order matches IonType in BioTypes.hpp.
// ---------------------------------------------------------------------------
inline constexpr double kRestIntraNa = 10.0;
inline constexpr double kRestIntraK  = 140.0;
inline constexpr double kRestIntraCa = 1e-4;   // 100 nM
inline constexpr double kRestIntraCl = 5.5;
inline constexpr double kRestIntraMg = 0.5;
inline constexpr double kRestIntraA  = 145.5;  // immobile anion, closes intracellular electroneutrality
inline constexpr double kRestIntraH  = 6.3e-5; // pH 7.2

inline constexpr double kRestExtraNa = 145.0;
inline constexpr double kRestExtraK  = 4.0;
inline constexpr double kRestExtraCa = 1.2;
inline constexpr double kRestExtraCl = 134.0;  // with A- 19.4 closes ECS electroneutrality
inline constexpr double kRestExtraMg = 1.0;
inline constexpr double kRestExtraA  = 19.4;   // defect #14: ECS electroneutrality anion pool
inline constexpr double kRestExtraH  = 4.0e-5; // pH 7.4

inline constexpr double kAtpRest_mM  = 5.0;
inline constexpr double kAtpMin_mM   = 0.0;
inline constexpr double kAtpMax_mM   = 5.0;    // defect #12: ATP bounded in [0, 5] mM

// ---------------------------------------------------------------------------
// Multi-rate scheduling
// ---------------------------------------------------------------------------
inline constexpr double kDtFastDefault_ms = 0.025;
inline constexpr double kDtFastCoarse_ms  = 0.05;
inline constexpr double kDtMedium_ms      = 0.5;
inline constexpr double kDtSlow_ms        = 25.0;
inline constexpr double kPacerPeriod3_ms  = 25.0;   // 3 game ticks at 120 Hz
inline constexpr int    kPacerTicksPerPeriod = 3;

// ---------------------------------------------------------------------------
// Presynaptic bouton microdomain (PRESYNAPSE_BOUTON design note)
// ---------------------------------------------------------------------------
inline constexpr double kBoutonGAxial_pS     = 300.0;  // axon <-> bouton divider conductance
inline constexpr double kBoutonGK_pS         = 30.0;   // bouton K leak in the divider
inline constexpr double kBoutonGNa_pS        = 1.5;    // bouton Na leak in the divider
inline constexpr double kBoutonVolume_um3    = 0.1;    // microdomain volume
inline constexpr double kBoutonCaRest_mM     = 1e-4;   // 100 nM
inline constexpr double kBoutonCaTau_ms      = 5.0;    // microdomain clearance
inline constexpr double kBoutonCav21Count    = 40.0;   // Cav2.1 channels per active zone
inline constexpr double kBoutonCav21PermArea_um3_per_ms = 5.0e-4; // single-channel P * A
inline constexpr double kCav21MVhalf_mV      = -11.0;  // P/Q-type activation (m^2)
inline constexpr double kCav21MK_mV          = 4.5;
inline constexpr double kCav21MTau_ms        = 0.4;
inline constexpr double kCav21HVhalf_mV      = -50.0;  // voltage-dependent inactivation
inline constexpr double kCav21HK_mV          = 6.0;
inline constexpr double kCav21HTau_ms        = 80.0;
inline constexpr double kSytKd_uM            = 10.0;   // synaptotagmin-1 Ca2+ sensor
inline constexpr double kSytHill             = 4.0;
inline constexpr double kReleaseRateMax_per_ms = 6.0;  // max vesicle fusion rate per RRP vesicle
inline constexpr double kVesicleNtAmount_mM  = 0.05;   // cleft concentration per released vesicle
inline constexpr double kCleftTauGlu_ms      = 1.2;
inline constexpr double kCleftTauGaba_ms     = 2.5;
inline constexpr double kCleftTauMonoamine_ms = 50.0;
inline constexpr double kActiveSynVPre_mV    = -45.0;  // active-synapse fast-tier gate
inline constexpr double kActiveSynCaFactor   = 1.5;
inline constexpr double kActiveSynCleftMin_mM = 1e-6;

// Spine microdomain
inline constexpr double kSpineVolume_um3     = 0.05;
inline constexpr double kSpineCaRest_mM      = 1e-4;
inline constexpr double kSpineCaTau_ms       = 12.0;

// ---------------------------------------------------------------------------
// Corrected mechanism / cascade constants (audited defects)
// ---------------------------------------------------------------------------
inline constexpr double kKnaNaEc50_mM          = 41.0;    // defect #1 (was 0.041)
inline constexpr double kKnaHill               = 3.4;
inline constexpr double kCrebCaKd_mM           = 0.0005;  // defect #4: 0.5 uM (was 0.5 mM)
inline constexpr double kKv7Pip2Init           = 1.0;     // defect #5
inline constexpr double kCaLHcdiInit           = 1.0;     // defect #6
inline constexpr double kNmdaCdiCoagonistInit  = 1.0;     // defect #3
inline constexpr double kPmcaAtpPerCa          = 1.0;     // defect #7 (was 2)
inline constexpr double kNakAtpPerCycle        = 1.0;     // 3 Na+ out / 2 K+ in per ATP
inline constexpr double kPumpGuardEpsilon      = 1e-12;   // defect #12
inline constexpr double kEcbTau_ms             = 250.0;   // defect #13: dt-invariant decay
inline constexpr double kNcxCaGuard_mM         = 1e-9;    // defect #11
inline constexpr double kNcxKmNai_mM           = 12.29;   // Shannon et al. 2004
inline constexpr double kNcxKmNao_mM           = 87.5;
inline constexpr double kNcxKmCai_mM           = 0.00359;
inline constexpr double kNcxKmCao_mM           = 1.3;
inline constexpr double kNcxKsat               = 0.27;
inline constexpr double kNcxEta                = 0.35;
inline constexpr double kNcxKdAct_mM           = 0.000256;

// NMDA Mg2+ block (Jahr & Stevens 1990): B = 1 / (1 + [Mg]o / 3.57 * exp(-0.062 V)).
inline constexpr double kNmdaMgKd_mM           = 3.57;
inline constexpr double kNmdaMgSlope_per_mV    = 0.062;

// Single-channel conductances (pS) for density -> conductance conversion.
inline constexpr double kGammaNav16_pS   = 15.0;
inline constexpr double kGammaNav12_pS   = 15.0;
inline constexpr double kGammaNav11_pS   = 17.0;
inline constexpr double kGammaKv11_pS    = 12.0;
inline constexpr double kGammaKv21_pS    = 8.0;
inline constexpr double kGammaKv31_pS    = 27.0;
inline constexpr double kGammaKv42_pS    = 6.0;
inline constexpr double kGammaKv7_pS     = 5.0;
inline constexpr double kGammaSk_pS      = 10.0;
inline constexpr double kGammaBk_pS      = 200.0;
inline constexpr double kGammaKir_pS     = 30.0;
inline constexpr double kGammaKna_pS     = 180.0;
inline constexpr double kGammaHcn2_pS    = 1.5;
inline constexpr double kGammaCav13_pS   = 2.0;
inline constexpr double kGammaCaL_pS     = 2.0;
inline constexpr double kGammaCav21_pS   = 2.4;
inline constexpr double kGammaCav31_pS   = 7.5;
inline constexpr double kGammaPiezo2_pS  = 16.0;
inline constexpr double kGammaK2p_pS     = 14.0;
inline constexpr double kGammaNalcn_pS   = 27.0;
inline constexpr double kGammaAmpa_pS    = 10.0;
inline constexpr double kGammaNmda_pS    = 50.0;
inline constexpr double kGammaGabaa_pS   = 27.0;
inline constexpr double kGammaCx36_pS    = 14.0;

// AIS Nav density window (channels / um^2), AIS design note.
inline constexpr double kAisNavDensityMin = 110.0;
inline constexpr double kAisNavDensityMax = 300.0;

} // namespace BioCore
