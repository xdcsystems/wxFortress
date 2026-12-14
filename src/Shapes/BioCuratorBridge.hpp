#pragma once

// BioCuratorBridge: game-side bridge to the BioCore Curator brain (Stage 3).
//
// The header is pure: it never includes BioCore headers, so it compiles in every build. The brain
// itself lives behind a pimpl in BioCuratorBridge.cpp and is only compiled in when
// WXFORTRESS_ENABLE_BIOCORE=1; otherwise every call is a zero-overhead stub (no thread, no disk
// I/O, pollAdvice() returns active == false).
//
// Threading model (when enabled):
//   * The game thread (120 Hz) calls publishInput(), raiseFlags() and pollAdvice(), which are
//     wait-free, and requestConsolidation(), which briefly acquires the worker's condition-variable
//     mutex to post the command (tick() and consolidate() run on the worker outside that lock, so
//     the hold time is a few instructions, never a brain step).
//   * One worker thread exclusively owns BioCore::BioCuratorBrain and ticks it at 5 Hz.
//   * Game -> worker: 3-slot triple buffer of InputSnapshot + an OR-accumulated flag word, so
//     one-shot events (REWARD / PUNISH / STAGE_CLEARED / LIFE_LOST) are never lost.
//   * Worker -> game: 3-slot triple buffer of CuratorAdvice.
//   * A 4-state adaptive watchdog (Nominal / Scaled / Cooldown / Disabled) bounds the CPU cost on
//     slow 2-core CPUs and isolates numerical faults (corrupt state is never written to disk).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>

namespace BioCurator
{
    enum class ProtocolBias : int8_t
    {
        Stabilize = -1,
        Neutral = 0,
        Escalate = 1,
    };

    enum class RobotTacticHint : uint8_t
    {
        Hold = 0,
        SkillShot = 1,
        RedPriority = 2,
    };

    enum class ModulatorHint : uint8_t
    {
        None = 0,
        Dopamine = 1,
        Serotonin = 2,
        Noradrenaline = 3,
        Endocannabinoid = 4,
    };

    enum class WatchdogTier : uint8_t
    {
        Nominal = 0,  // 200 ms of biological time per 5 Hz tick (1:1 real time)
        Scaled = 1,   // 100 / 50 / 25 ms per tick (CPU budget exceeded)
        Cooldown = 2, // advice inactive for kCooldownMs (CPU overrun or fault)
        Disabled = 3, // latched off for the rest of the session
    };

    // Mirrors BioCore::LoadStatus (checked in BioCuratorBridge.cpp).
    enum class BrainLoadStatus : uint8_t
    {
        LoadedV15 = 0,
        MigratedV14 = 1,
        RecoveredFromBackup = 2,
        ResetToDefault = 3,
        NotLoaded = 0xFF, // no brain path, not started yet, or the build has no BioCore
    };

    // InputSnapshot::flags bits; values match BioCore::CuratorFlag (static_assert in the .cpp).
    enum CuratorFlagBit : uint8_t
    {
        CURATOR_FLAG_REWARD = 0x01,
        CURATOR_FLAG_PUNISH = 0x02,
        CURATOR_FLAG_STAGE_CLEARED = 0x04,
        CURATOR_FLAG_LIFE_LOST = 0x08,
    };

    // Game -> Curator observation (values are clamped by the brain on use).
    struct InputSnapshot
    {
        double brickBreakRate { 0.0 };    // bricks / s (0 .. 20)
        double resonanceNorm { 0.0 };     // 0 .. 1
        double dryBouncePressure { 0.0 }; // 0 .. 1
        double breachImpulse { 0.0 };     // 0 .. 1, decays over ~3 s
        double skillShotImpulse { 0.0 };  // 0 .. 1, decays over ~2 s
        double recordGapNorm { 0.0 };     // 0 .. 1 (distance to the record)
        uint32_t stageIndex { 0 };
        uint8_t flags { 0 };              // CuratorFlagBit
    };

    // Bio-AI Level Architect genome: seven normalized [0..1] axes read out of the Curator state on
    // the worker thread (EMA-smoothed), plus a signature of the learned brain state. Neutral
    // (all 0.5, signature 0) while the Curator is inactive or the build has no BioCore.
    struct LevelGenome
    {
        float density { 0.5f };         // [0..1] overall brick fill & wall thickness
        float armorRatio { 0.5f };      // [0..1] BLUE armor weight & narrow corridors
        float redClusterRatio { 0.5f }; // [0..1] RED 3x3 chain-blast cluster density
        float purpleRatio { 0.5f };     // [0..1] PURPLE +10% speed-lane share
        float yellowRatio { 0.5f };     // [0..1] YELLOW capsule/score economy share
        float tunnelOpenness { 0.5f };  // [0..1] width & count of ceiling breach channels
        float archetypeBias { 0.5f };   // [0..1] fortress silhouette selector (NE / synchrony)
        uint64_t neuralSignature { 0 }; // deterministic mix of activeSynapses & quantized EMA genome
    };

    static_assert( std::is_trivially_copyable_v<LevelGenome>, "LevelGenome must be trivially copyable" );

    // Bio-AI Flow-State ball speed scale bounds (invisible, contact-only DDA in ShapesManager).
    inline constexpr float kBallSpeedScaleMin = 0.78f;
    inline constexpr float kBallSpeedScaleMax = 1.12f;
    inline constexpr float kBallSpeedScaleNeutral = 1.0f;

    // Curator -> game advice. active == false means: ignore every hint (bit-identical fallback).
    struct CuratorAdvice
    {
        bool active { false };
        ProtocolBias protocolBias { ProtocolBias::Neutral };
        RobotTacticHint robotTactic { RobotTacticHint::Hold };
        float stagePressureBias { 0.0f }; // -1 .. +1
        bool triggerSlowMoSalience { false };
        ModulatorHint dominantModulator { ModulatorHint::None };
        WatchdogTier tier { WatchdogTier::Nominal };
        uint32_t activeSynapses { 0 };
        uint64_t tickCount { 0 };
        float ballSpeedScale { kBallSpeedScaleNeutral }; // [kBallSpeedScaleMin, kBallSpeedScaleMax]
        LevelGenome levelGenome {};                      // neutral unless active
    };

    static_assert( std::is_trivially_copyable_v<InputSnapshot>, "InputSnapshot must be trivially copyable" );
    static_assert( std::is_trivially_copyable_v<CuratorAdvice>, "CuratorAdvice must be trivially copyable" );

    // Target ball speed scale from the Curator state. Serotonin (confounded by stage-clear and
    // defence inputs) and ungated noradrenaline (rises on breaches AND skill shots) are left out.
    // struggleRelief (0 .. 1) is the life-lost latch kept by the bridge worker.
    inline float computeTargetBallSpeedScale(
        float stagePressureBias,
        int protocolVote,
        float daLevel,
        float ecbLevel,
        float struggleRelief ) noexcept
    {
        const float pressure = std::isfinite( stagePressureBias ) ? std::clamp( stagePressureBias, -1.0f, 1.0f ) : 0.0f;
        const float vote = static_cast<float>( std::clamp( protocolVote, -1, 1 ) );
        const float daCentered = std::isfinite( daLevel ) ? ( std::clamp( daLevel, 0.0f, 1.0f ) - 0.5f ) : 0.0f;
        const float ecbDamp = std::isfinite( ecbLevel ) ? ( std::max )( 0.0f, std::clamp( ecbLevel, 0.0f, 1.0f ) - 0.5f ) : 0.0f;
        const float relief = std::isfinite( struggleRelief ) ? std::clamp( struggleRelief, 0.0f, 1.0f ) : 0.0f;

        const float raw = 1.0f
            + 0.06f * pressure
            + 0.02f * vote
            + 0.08f * daCentered
            - 0.04f * ecbDamp
            - 0.26f * relief;
        return std::clamp( raw, kBallSpeedScaleMin, kBallSpeedScaleMax );
    }

    // Life-lost relief latch: +0.45 per lost life (max 1), halved on REWARD, quartered on
    // STAGE_CLEARED. Applied on every worker tick, fresh input or not.
    inline float latchStruggleRelief( float relief, uint8_t flags ) noexcept
    {
        float r = std::isfinite( relief ) ? std::clamp( relief, 0.0f, 1.0f ) : 0.0f;
        if ( ( flags & CURATOR_FLAG_LIFE_LOST ) != 0u )
            r = ( std::min )( 1.0f, r + 0.45f );
        if ( ( flags & CURATOR_FLAG_REWARD ) != 0u )
            r *= 0.50f;
        if ( ( flags & CURATOR_FLAG_STAGE_CLEARED ) != 0u )
            r *= 0.25f;
        return r;
    }

    // Relief decay (30 s time constant). The bridge passes the active wall-time tick period, never
    // the watchdog's biological duration, so the 30 s hold out is real seconds in every tier. Called
    // only for fresh input, i.e. during active play, so a pause or a launch countdown never erodes it.
    inline float decayStruggleRelief( float relief, double dtMs ) noexcept
    {
        const float r = std::isfinite( relief ) ? std::clamp( relief, 0.0f, 1.0f ) : 0.0f;
        if ( !std::isfinite( dtMs ) || dtMs <= 0.0 )
            return r;
        return r * std::exp( -static_cast<float>( dtMs ) / 30000.0f );
    }

    // Positive streak (Flow sawtooth rebound): a confident stretch of play releases the residual
    // life-lost relief much faster than the 30 s decay. A streak is a fresh snapshot with no
    // LIFE_LOST / PUNISH flag and no breach in flight, on an x4+ resonance chain (resonanceNorm =
    // (mult - 1) / 7, so x4 = 0.4286; x3 = 0.2857 stays out) or right after a skill shot.
    inline constexpr double kStreakResonanceMin = 0.42;
    inline constexpr double kStreakSkillShotMin = 0.6;
    inline constexpr double kStreakBreachMax = 0.1;
    inline constexpr double kStreakReliefTauMs = 610.0; // x0.72 per 200 ms streak tick

    inline bool isPositiveStreak( const InputSnapshot& in ) noexcept
    {
        // A non-finite observation (NaN or +-Inf) is never a streak: tick() would otherwise erode the
        // relief before inputFinite() rejects the snapshot.
        if ( !std::isfinite( in.breachImpulse ) || !std::isfinite( in.resonanceNorm ) || !std::isfinite( in.skillShotImpulse ) )
            return false;
        if ( ( in.flags & ( CURATOR_FLAG_LIFE_LOST | CURATOR_FLAG_PUNISH ) ) != 0u )
            return false;
        if ( !( in.breachImpulse < kStreakBreachMax ) )
            return false;
        return in.resonanceNorm >= kStreakResonanceMin || in.skillShotImpulse > kStreakSkillShotMin;
    }

    // Extra relief erosion over dtMs of wall time during a positive streak.
    inline float erodeStreakRelief( float relief, double dtMs ) noexcept
    {
        const float r = std::isfinite( relief ) ? std::clamp( relief, 0.0f, 1.0f ) : 0.0f;
        if ( !std::isfinite( dtMs ) || dtMs <= 0.0 )
            return r;
        return r * std::exp( -static_cast<float>( dtMs / kStreakReliefTauMs ) );
    }

    // Linear fade times of the one-shot observation impulses (the game decays them at this rate
    // during play; the bridge keeps the same schedule while it re-feeds a stale snapshot).
    inline constexpr double kBreachImpulseDecaySec = 3.0;
    inline constexpr double kSkillShotImpulseDecaySec = 2.0;

    // Pause / NEWROUND: no fresh snapshot arrives and the worker re-feeds the last one. Its
    // impulses keep fading by the elapsed wall time instead of holding a stale 1.0 for as long as
    // the player waits; every other field is kept as last observed.
    inline void decayStaleImpulses( InputSnapshot& in, double elapsedMs ) noexcept
    {
        if ( !std::isfinite( elapsedMs ) || elapsedMs <= 0.0 )
            return;
        const double dt = elapsedMs / 1000.0;
        in.breachImpulse = std::isfinite( in.breachImpulse )
            ? ( std::max )( 0.0, in.breachImpulse - dt / kBreachImpulseDecaySec )
            : 0.0;
        in.skillShotImpulse = std::isfinite( in.skillShotImpulse )
            ? ( std::max )( 0.0, in.skillShotImpulse - dt / kSkillShotImpulseDecaySec )
            : 0.0;
    }

    // Time-invariant asymmetric EMA of the speed scale: fast down (tau 460 ms, alpha ~0.35 per
    // 200 ms), slow up (tau 1230 ms, alpha ~0.15 per 200 ms). One 200 ms step equals four 50 ms
    // steps toward the same target. The bridge feeds it the wall-time tick period, so the response
    // is the same in wall-clock seconds in every watchdog tier.
    inline float smoothBallSpeedScale( float smoothed, float target, double dtMs ) noexcept
    {
        const float cur = std::isfinite( smoothed ) ? std::clamp( smoothed, kBallSpeedScaleMin, kBallSpeedScaleMax )
                                                    : kBallSpeedScaleNeutral;
        const float tgt = std::isfinite( target ) ? std::clamp( target, kBallSpeedScaleMin, kBallSpeedScaleMax )
                                                  : kBallSpeedScaleNeutral;
        if ( !std::isfinite( dtMs ) || dtMs <= 0.0 )
            return cur;
        const float tauMs = ( tgt < cur ) ? 460.0f : 1230.0f;
        const float alpha = 1.0f - std::exp( -static_cast<float>( dtMs ) / tauMs );
        return std::clamp( cur + alpha * ( tgt - cur ), kBallSpeedScaleMin, kBallSpeedScaleMax );
    }

    // ---- Watchdog budget ----------------------------------------------------------------------
    inline constexpr double kTickPeriodMs = 200.0;          // 5 Hz
    inline constexpr double kMinYieldMs = 10.0;             // minimum pause between ticks
    inline constexpr double kNominalBudgetMs = 160.0;       // EMA wall-time budget per tick
    inline constexpr double kSingleTickLimitMs = 250.0;     // one tick above this scales down
    inline constexpr double kRecoverBelowMs = 80.0;         // EMA below this ...
    inline constexpr unsigned int kRecoverTicks = 10u;      // ... for this many ticks scales up
    inline constexpr double kOverrunMs = 500.0;             // at the floor level ...
    inline constexpr unsigned int kOverrunTicks = 3u;       // ... this many ticks trip Cooldown
    inline constexpr double kCooldownMs = 10000.0;
    inline constexpr unsigned int kMaxCooldownTrips = 3u;   // then Disabled for the session
    inline constexpr double kConservationLimit = 1e-9;      // relative ion amount error
    inline constexpr double kConsolidationBioMs = 20000.0;  // offline time per consolidation
    inline constexpr int kBioLevelCount = 4;
    // Biological time per tick, by level: exact multiples of the 25 ms slow tier and 0.05 ms fast step.
    inline constexpr double kBioLevelsMs[ kBioLevelCount ] = { 200.0, 100.0, 50.0, 25.0 };
    inline constexpr uint64_t kDefaultSeed = 0xC0A7E5EEDull;

    struct BridgeConfig
    {
        std::string brainPath;       // empty: no persistence
        uint64_t seed { kDefaultSeed };
    };

    class BioCuratorBridge
    {
        public:
            BioCuratorBridge();
            ~BioCuratorBridge();

            BioCuratorBridge( const BioCuratorBridge& ) = delete;
            BioCuratorBridge& operator=( const BioCuratorBridge& ) = delete;
            BioCuratorBridge( BioCuratorBridge&& ) = delete;
            BioCuratorBridge& operator=( BioCuratorBridge&& ) = delete;

            // True when the build integrates BioCore (WXFORTRESS_ENABLE_BIOCORE=1).
            static bool isAvailable() noexcept;

            // Starts the worker thread (loads brainPath on the worker, never on the caller).
            // Returns false in a build without BioCore, when already started, or on failure.
            bool start( const BridgeConfig& cfg );

            // Idempotent. Wakes the worker immediately, runs one final consolidation + save
            // (only if ticks ran, no numerical fault is latched and a path is set; under CPU
            // overload the consolidation is skipped but the save still runs) and joins.
            void stop() noexcept;

            bool isRunning() const noexcept;

            // ---- Game thread ------------------------------------------------------------------
            // Wait-free.
            void publishInput( const InputSnapshot& in ) noexcept;
            void raiseFlags( uint8_t flags ) noexcept;
            // Latest advice (single consumer: the game thread). Wait-free.
            CuratorAdvice pollAdvice() noexcept;
            // Consolidation (and an atomic save) on the worker at its next wake-up. Not wait-free:
            // briefly acquires the worker CV mutex to post the command (the worker never holds it
            // across tick() / consolidate()). Consolidation is skipped under CPU overload
            // (Cooldown / Disabled); the save still runs.
            void requestConsolidation( bool saveAfter ) noexcept;

            // ---- Observation (any thread) -----------------------------------------------------
            WatchdogTier watchdogTier() const noexcept;
            double bioDurationMs() const noexcept;
            unsigned int cooldownTrips() const noexcept;
            bool numericalFault() const noexcept;
            BrainLoadStatus loadStatus() const noexcept;
            bool startupComplete() const noexcept;
            uint32_t completedSaves() const noexcept;
            uint32_t completedConsolidations() const noexcept;

            // ---- Deterministic test hooks (no worker thread; the caller plays the worker) -----
            // Builds the brain and runs the worker's startup (load / backup restore) synchronously.
            bool openForTest( const BridgeConfig& cfg );
            // One worker tick with a simulated wall time instead of the measured one (the CPU cost
            // the watchdog sees; the speed-control pacing uses the nominal kTickPeriodMs). While in
            // Cooldown the simulated wall time counts down the cooldown instead of stepping.
            // freshInput == false plays a tick without a new snapshot (pause / countdown): like the
            // worker it re-feeds the last fresh snapshot with faded impulses; only in.flags is used.
            CuratorAdvice stepForTest( const InputSnapshot& in, double simulatedWallMs, bool freshInput = true );
            // Worker-owned speed-control state (test observation only).
            float struggleReliefForTest() const noexcept;
            // Consolidation (+ save) exactly as requestConsolidation() runs it on the worker.
            bool consolidateForTest( bool saveAfter );
            // The worker's input drain: newest snapshot (if any) with all accumulated flags.
            bool drainInputForTest( InputSnapshot& out ) noexcept;
            // Adds a relative conservation error to the next tick's post-step check.
            void injectConservationFaultForTest( double relativeError ) noexcept;

        private:
            struct Impl;
            std::unique_ptr<Impl> m_impl;
    };
} // namespace BioCurator
