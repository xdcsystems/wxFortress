#include "BioCuratorBridge.hpp"

#if defined( WXFORTRESS_ENABLE_BIOCORE ) && WXFORTRESS_ENABLE_BIOCORE

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>

#include "BioCore/BioCuratorBrain.hpp"

namespace BioCurator
{
    // ---- Contract with BioCore ------------------------------------------------------------------
    static_assert( static_cast<uint8_t>( CURATOR_FLAG_REWARD ) == static_cast<uint8_t>( BioCore::CURATOR_FLAG_REWARD ),
                   "flag mismatch" );
    static_assert( static_cast<uint8_t>( CURATOR_FLAG_PUNISH ) == static_cast<uint8_t>( BioCore::CURATOR_FLAG_PUNISH ),
                   "flag mismatch" );
    static_assert( static_cast<uint8_t>( CURATOR_FLAG_STAGE_CLEARED ) == static_cast<uint8_t>( BioCore::CURATOR_FLAG_STAGE_CLEARED ),
                   "flag mismatch" );
    static_assert( static_cast<uint8_t>( CURATOR_FLAG_LIFE_LOST ) == static_cast<uint8_t>( BioCore::CURATOR_FLAG_LIFE_LOST ),
                   "flag mismatch" );
    static_assert( kDefaultSeed == BioCore::kCuratorDefaultSeed, "seed mismatch" );
    static_assert( kBioLevelsMs[ 0 ] == BioCore::kCuratorTick_ms, "nominal tick mismatch" );
    static_assert( static_cast<uint8_t>( RobotTacticHint::Hold ) == static_cast<uint8_t>( BioCore::RobotTactic::Hold ) &&
                   static_cast<uint8_t>( RobotTacticHint::SkillShot ) == static_cast<uint8_t>( BioCore::RobotTactic::SkillShot ) &&
                   static_cast<uint8_t>( RobotTacticHint::RedPriority ) == static_cast<uint8_t>( BioCore::RobotTactic::RedPriority ),
                   "tactic mismatch" );
    static_assert( static_cast<uint8_t>( ModulatorHint::None ) == static_cast<uint8_t>( BioCore::Neuromodulator::None ) &&
                   static_cast<uint8_t>( ModulatorHint::Dopamine ) == static_cast<uint8_t>( BioCore::Neuromodulator::Dopamine ) &&
                   static_cast<uint8_t>( ModulatorHint::Serotonin ) == static_cast<uint8_t>( BioCore::Neuromodulator::Serotonin ) &&
                   static_cast<uint8_t>( ModulatorHint::Noradrenaline ) ==
                       static_cast<uint8_t>( BioCore::Neuromodulator::Noradrenaline ) &&
                   static_cast<uint8_t>( ModulatorHint::Endocannabinoid ) ==
                       static_cast<uint8_t>( BioCore::Neuromodulator::Endocannabinoid ),
                   "modulator mismatch" );
    static_assert( static_cast<uint8_t>( BrainLoadStatus::LoadedV15 ) == static_cast<uint8_t>( BioCore::LoadStatus::LoadedV15 ) &&
                   static_cast<uint8_t>( BrainLoadStatus::MigratedV14 ) == static_cast<uint8_t>( BioCore::LoadStatus::MigratedV14 ) &&
                   static_cast<uint8_t>( BrainLoadStatus::RecoveredFromBackup ) ==
                       static_cast<uint8_t>( BioCore::LoadStatus::RecoveredFromBackup ) &&
                   static_cast<uint8_t>( BrainLoadStatus::ResetToDefault ) ==
                       static_cast<uint8_t>( BioCore::LoadStatus::ResetToDefault ),
                   "load status mismatch" );

    namespace
    {
        constexpr uint8_t kCmdConsolidate = 0x01u;
        constexpr uint8_t kCmdSaveAfter = 0x02u;
        constexpr int kFloorLevel = kBioLevelCount - 1;
        constexpr double kEmaAlpha = 0.25;
        // Level genome EMA per Curator tick: single-tick spike jitter never swings a fortress.
        constexpr double kGenomeEmaAlpha = 0.20;
        constexpr uint32_t kNeuronSkillShot = 10u; // M3 Tactical N10 Cortex_SkillShot
        constexpr uint32_t kNeuronRedTarget = 11u; // M3 Tactical N11 Cortex_RedTarget
        constexpr uint32_t kNeuronDefense = 12u;   // M3 Tactical N12 Cortex_Defense
        constexpr double kTacticalShareGain = 6.0; // drive slope per unit of activity share

        // NaN / Inf -> neutral 0.5, otherwise clamped to [0, 1].
        float clamp01( double v ) noexcept
        {
            if ( !std::isfinite( v ) )
                return 0.5f;
            return static_cast<float>( std::clamp( v, 0.0, 1.0 ) );
        }

        double finiteOrZero( double v ) noexcept
        {
            return std::isfinite( v ) ? v : 0.0;
        }

        uint64_t splitMix64( uint64_t x ) noexcept
        {
            x += 0x9E3779B97F4A7C15ull;
            x = ( x ^ ( x >> 30 ) ) * 0xBF58476D1CE4E5B9ull;
            x = ( x ^ ( x >> 27 ) ) * 0x94D049BB133111EBull;
            return x ^ ( x >> 31 );
        }

        uint64_t quantizeAxis( float v ) noexcept
        {
            const float c = std::isfinite( v ) ? std::clamp( v, 0.0f, 1.0f ) : 0.5f;
            return static_cast<uint64_t>( std::lround( static_cast<double>( c ) * 1000.0 ) );
        }

        float blendAxis( float ema, float raw ) noexcept
        {
            return static_cast<float>( ( 1.0 - kGenomeEmaAlpha ) * static_cast<double>( ema ) +
                                       kGenomeEmaAlpha * static_cast<double>( raw ) );
        }

        // Wait-free single-producer / single-consumer triple buffer. The producer always owns one
        // slot, the consumer owns another, and the third ("middle") is exchanged atomically, so
        // neither side ever reads a slot the other is writing (no torn reads, no blocking).
        template <typename T>
        class TripleBuffer
        {
            static_assert( std::is_trivially_copyable_v<T>, "TripleBuffer needs a trivially copyable type" );

            public:
                // Producer only.
                void publish( const T& v ) noexcept
                {
                    m_slots[ m_writeIdx ].value = v;
                    const uint8_t prev = m_middleIdx.exchange(
                        static_cast<uint8_t>( m_writeIdx | kDirtyBit ), std::memory_order_acq_rel );
                    m_writeIdx = static_cast<uint8_t>( prev & kIndexMask );
                }

                // Consumer only. Returns false (and leaves out untouched) when nothing new was published.
                bool consume( T& out ) noexcept
                {
                    if ( ( m_middleIdx.load( std::memory_order_relaxed ) & kDirtyBit ) == 0u )
                        return false;
                    const uint8_t prev = m_middleIdx.exchange( m_readIdx, std::memory_order_acq_rel );
                    m_readIdx = static_cast<uint8_t>( prev & kIndexMask );
                    out = m_slots[ m_readIdx ].value;
                    return true;
                }

            private:
                static constexpr uint8_t kDirtyBit = 0x80u;
                static constexpr uint8_t kIndexMask = 0x03u;

                // One cache line per slot / index: no false sharing between the two cores.
                struct alignas( 64 ) Slot
                {
                    T value {};
                };

                Slot m_slots[ 3 ] {};
                alignas( 64 ) uint8_t m_writeIdx { 0 };                  // producer-only
                alignas( 64 ) std::atomic<uint8_t> m_middleIdx { 1 };    // shared
                alignas( 64 ) uint8_t m_readIdx { 2 };                   // consumer-only
        };

        // 4-state adaptive CPU / fault watchdog. Pure bookkeeping, owned by the worker.
        class Watchdog
        {
            public:
                WatchdogTier tier() const noexcept
                {
                    if ( m_disabled )
                        return WatchdogTier::Disabled;
                    if ( m_cooldown )
                        return WatchdogTier::Cooldown;
                    return ( m_level == 0 ) ? WatchdogTier::Nominal : WatchdogTier::Scaled;
                }

                int level() const noexcept { return m_level; }
                double bioMs() const noexcept { return kBioLevelsMs[ m_level ]; }
                unsigned int trips() const noexcept { return m_trips; }
                // False before the first completed tick and again after a Cooldown.
                bool hasCostHistory() const noexcept { return m_hasEma; }

                // CPU accounting of a completed tick.
                void onTickCompleted( double wallMs ) noexcept
                {
                    const double wall = ( std::isfinite( wallMs ) && wallMs >= 0.0 ) ? wallMs : kOverrunMs * 2.0;
                    m_ema = m_hasEma ? m_ema + kEmaAlpha * ( wall - m_ema ) : wall;
                    m_hasEma = true;

                    // Sustained overrun even at the 25 ms floor: CPU / thermal trouble.
                    if ( m_level == kFloorLevel && wall > kOverrunMs )
                    {
                        if ( ++m_overrun >= kOverrunTicks )
                        {
                            trip( false );
                            return;
                        }
                    }
                    else
                    {
                        m_overrun = 0u;
                    }

                    if ( ( m_ema > kNominalBudgetMs || wall > kSingleTickLimitMs ) && m_level < kFloorLevel )
                    {
                        ++m_level;
                        m_ema *= 0.5; // predicted cost at the halved biological duration
                        m_recover = 0u;
                        return;
                    }

                    if ( m_ema < kRecoverBelowMs && m_level > 0 )
                    {
                        if ( ++m_recover >= kRecoverTicks )
                        {
                            --m_level;
                            m_ema *= 2.0;
                            m_recover = 0u;
                        }
                        return;
                    }
                    m_recover = 0u;
                }

                // Cooldown (or Disabled after kMaxCooldownTrips trips / a repeated numerical fault).
                void trip( bool numerical ) noexcept
                {
                    ++m_trips;
                    if ( numerical )
                        ++m_numericalFaults;
                    m_cooldown = true;
                    if ( m_trips >= kMaxCooldownTrips || m_numericalFaults >= 2u )
                        m_disabled = true;
                    resetStreaks();
                }

                void disable() noexcept { m_disabled = true; }

                // Resume at the 25 ms floor.
                void finishCooldown() noexcept
                {
                    m_cooldown = false;
                    m_level = kFloorLevel;
                    resetStreaks();
                }

            private:
                void resetStreaks() noexcept
                {
                    m_hasEma = false;
                    m_ema = 0.0;
                    m_recover = 0u;
                    m_overrun = 0u;
                }

                int m_level { 0 };
                bool m_hasEma { false };
                double m_ema { 0.0 };
                unsigned int m_recover { 0u };
                unsigned int m_overrun { 0u };
                unsigned int m_trips { 0u };
                unsigned int m_numericalFaults { 0u };
                bool m_cooldown { false };
                bool m_disabled { false };
        };

        bool inputFinite( const InputSnapshot& in ) noexcept
        {
            return std::isfinite( in.brickBreakRate ) && std::isfinite( in.resonanceNorm ) &&
                   std::isfinite( in.dryBouncePressure ) && std::isfinite( in.breachImpulse ) &&
                   std::isfinite( in.skillShotImpulse ) && std::isfinite( in.recordGapNorm );
        }

        bool outputFinite( const BioCore::CuratorStepResult& r ) noexcept
        {
            return std::isfinite( r.mean_firing_rate_hz ) && std::isfinite( r.synchrony_index ) &&
                   std::isfinite( r.max_conservation_err ) && std::isfinite( r.stage_pressure_bias ) &&
                   std::isfinite( r.da_level ) && std::isfinite( r.serotonin_level ) &&
                   std::isfinite( r.ecb_level ) && std::isfinite( r.ne_level );
        }

        BioCore::CuratorInput toCuratorInput( const InputSnapshot& in ) noexcept
        {
            BioCore::CuratorInput ci {};
            ci.brick_break_rate = in.brickBreakRate;
            ci.resonance_norm = in.resonanceNorm;
            ci.dry_bounce_pressure = in.dryBouncePressure;
            ci.breach_impulse = in.breachImpulse;
            ci.skill_shot_impulse = in.skillShotImpulse;
            ci.record_gap_norm = in.recordGapNorm;
            ci.stage_index = in.stageIndex;
            ci.flags = in.flags;
            return ci;
        }

        ProtocolBias toProtocolBias( BioCore::ProtocolVote vote ) noexcept
        {
            switch ( vote )
            {
                case BioCore::ProtocolVote::Escalate:
                    return ProtocolBias::Escalate;
                case BioCore::ProtocolVote::Stabilize:
                    return ProtocolBias::Stabilize;
                case BioCore::ProtocolVote::Neutral:
                    break;
            }
            return ProtocolBias::Neutral;
        }
    } // namespace

    struct BioCuratorBridge::Impl
    {
        using Clock = std::chrono::steady_clock;

        // ---- Shared (lock-free) --------------------------------------------------------------
        TripleBuffer<InputSnapshot> inputBuf {};
        TripleBuffer<CuratorAdvice> adviceBuf {};

        BridgeConfig cfg {};

        std::atomic<uint8_t> pendingFlags { 0 };
        std::atomic<uint8_t> pendingCmd { 0 };

        std::atomic<uint8_t> obsTier { static_cast<uint8_t>( WatchdogTier::Nominal ) };
        std::atomic<uint8_t> obsLoad { static_cast<uint8_t>( BrainLoadStatus::NotLoaded ) };
        std::atomic<int> obsLevel { 0 };
        std::atomic<unsigned int> obsTrips { 0u };
        std::atomic<bool> obsFault { false };
        std::atomic<bool> obsStartup { false };
        std::atomic<uint32_t> obsSaves { 0u };
        std::atomic<uint32_t> obsConsolidations { 0u };
        std::atomic<bool> running { false };

        // ---- Game thread only ----------------------------------------------------------------
        CuratorAdvice lastAdvice {};
        bool testMode { false };
        bool shutdownDone { false };

        // ---- Worker only (or the test caller standing in for it) -----------------------------
        std::unique_ptr<BioCore::BioCuratorBrain> brain;
        Watchdog watchdog {};
        InputSnapshot lastInput {};
        Clock::time_point lastDrainAt;
        uint64_t ticksRan { 0u };
        double cooldownElapsedMs { 0.0 };
        Clock::time_point cooldownStart;
        double injectedFault { 0.0 };
        float struggleRelief { 0.0f };                       // life-lost latch (speed control)
        float smoothedSpeedScale { kBallSpeedScaleNeutral }; // EMA of the target speed scale
        LevelGenome emaGenome {};                            // EMA of the raw level genome
        std::atomic<float> obsStruggleRelief { 0.0f };
        bool drainedOnce { false };
        bool numericalFault { false };
        bool emaInitialized { false };

        // ---- Lifecycle -----------------------------------------------------------------------
        bool stopRequested { false };
        std::mutex mtx;
        std::condition_variable cv;
        std::thread worker;

        void updateObservation() noexcept
        {
            obsTier.store( static_cast<uint8_t>( watchdog.tier() ), std::memory_order_release );
            obsLevel.store( watchdog.level(), std::memory_order_release );
            obsTrips.store( watchdog.trips(), std::memory_order_release );
            obsFault.store( numericalFault, std::memory_order_release );
        }

        CuratorAdvice baseAdvice() const noexcept
        {
            CuratorAdvice a {};
            a.tier = watchdog.tier();
            if ( brain )
            {
                a.activeSynapses = static_cast<uint32_t>( brain->activeSynapses() );
                a.tickCount = brain->tickCount();
            }
            return a;
        }

        CuratorAdvice publishInactive() noexcept
        {
            const CuratorAdvice a = baseAdvice();
            adviceBuf.publish( a );
            updateObservation();
            return a;
        }

        // Loads the persisted brain; a recovered backup is written back to the primary file here,
        // so BioCuratorBrain::loadValidated() itself stays free of save side effects.
        void loadBrain()
        {
            if ( cfg.brainPath.empty() )
                return;
            const BioCore::LoadStatus st = brain->loadValidated( cfg.brainPath, cfg.seed );
            if ( st == BioCore::LoadStatus::RecoveredFromBackup && brain->saveAtomic( cfg.brainPath ) )
                obsSaves.fetch_add( 1u, std::memory_order_acq_rel );
            obsLoad.store( static_cast<uint8_t>( st ), std::memory_order_release );
        }

        void resetSpeedControl() noexcept
        {
            struggleRelief = 0.0f;
            smoothedSpeedScale = kBallSpeedScaleNeutral;
            obsStruggleRelief.store( 0.0f, std::memory_order_release );
        }

        // Wall time of this active tick for the speed-control pacing (relief decay, streak erosion,
        // speed EMA), independent of the watchdog's biological duration: kTickPeriodMs when simulated,
        // on the first tick and right after a Cooldown; otherwise the measured wall time since the
        // previous active tick (the worker's drain interval), clamped to [kMinYieldMs, 2 x kTickPeriodMs].
        double activeTickWallMs( bool simulated, double liveElapsedMs ) const noexcept
        {
            if ( simulated || !watchdog.hasCostHistory() || !std::isfinite( liveElapsedMs ) )
                return kTickPeriodMs;
            return std::clamp( liveElapsedMs, kMinYieldMs, 2.0 * kTickPeriodMs );
        }

        void resetLevelGenome() noexcept
        {
            emaGenome = LevelGenome {};
            emaInitialized = false;
        }

        // Transcription / activity of one M3 Tactical neuron: pCreb * 2.5 + spikes * 0.08, the spikes
        // of the rolling 200 ms biological window (the same evidence in every watchdog tier).
        double tacticalActivity( uint32_t neuron ) const noexcept
        {
            const double creb = ( std::max )( 0.0, finiteOrZero( brain->pCreb( neuron ) ) );
            const double spikes = static_cast<double>( brain->windowSpikes( neuron ) );
            return creb * 2.5 + spikes * 0.08;
        }

        // Tactical drives in [0, 1] from the SkillShot / RedTarget / Defense activity shares (0.5 =
        // even share). pCreb integrates every active neuron over the whole session, so its
        // absolute level mostly measures time played; the share tells which tactic dominates.
        void tacticalDrives( double& skillDrive, double& redDrive, double& defDrive ) const noexcept
        {
            const double skill = tacticalActivity( kNeuronSkillShot );
            const double red = tacticalActivity( kNeuronRedTarget );
            const double def = tacticalActivity( kNeuronDefense );
            const double sum = skill + red + def;
            if ( !std::isfinite( sum ) || sum <= 1e-12 )
            {
                skillDrive = redDrive = defDrive = 0.5;
                return;
            }
            const auto drive = [ sum ]( double v ) {
                return std::clamp( 0.5 + kTacticalShareGain * ( v / sum - 1.0 / 3.0 ), 0.0, 1.0 );
            };
            skillDrive = drive( skill );
            redDrive = drive( red );
            defDrive = drive( def );
        }

        // Level genome readout of one completed tick (worker only, read-only brain getters).
        LevelGenome updateLevelGenome( const BioCore::CuratorStepResult& res ) noexcept
        {
            const double pressure01 = 0.5 * ( std::clamp( finiteOrZero( res.stage_pressure_bias ), -1.0, 1.0 ) + 1.0 );
            const double da = std::clamp( finiteOrZero( res.da_level ), 0.0, 1.0 );
            const double ser = std::clamp( finiteOrZero( res.serotonin_level ), 0.0, 1.0 );
            const double ecb = std::clamp( finiteOrZero( res.ecb_level ), 0.0, 1.0 );
            const double ne = std::clamp( finiteOrZero( res.ne_level ), 0.0, 1.0 );
            const double sync = std::clamp( finiteOrZero( res.synchrony_index ), 0.0, 1.0 );
            double skillDrive = 0.5;
            double redDrive = 0.5;
            double defDrive = 0.5;
            tacticalDrives( skillDrive, redDrive, defDrive );
            const double escalate = ( res.protocol_vote == BioCore::ProtocolVote::Escalate ) ? 1.0 : 0.25;

            LevelGenome raw {};
            raw.density = clamp01( 0.55 * pressure01 + 0.25 * da + 0.20 * ( 1.0 - defDrive ) );
            raw.armorRatio = clamp01( 0.45 * pressure01 + 0.35 * skillDrive + 0.20 * da );
            raw.redClusterRatio = clamp01( 0.50 * redDrive + 0.30 * da + 0.20 * ( 1.0 - ser ) );
            raw.purpleRatio = clamp01( 0.45 * pressure01 + 0.35 * ne + 0.20 * escalate );
            raw.yellowRatio = clamp01( 0.40 * defDrive + 0.30 * ser + 0.30 * ecb );
            raw.tunnelOpenness = clamp01( 0.45 * ( 1.0 - pressure01 ) + 0.30 * defDrive + 0.25 * ser );
            raw.archetypeBias = clamp01( 0.60 * ne + 0.40 * sync );

            if ( !emaInitialized )
            {
                emaGenome = raw;
                emaInitialized = true;
            }
            else
            {
                emaGenome.density = blendAxis( emaGenome.density, raw.density );
                emaGenome.armorRatio = blendAxis( emaGenome.armorRatio, raw.armorRatio );
                emaGenome.redClusterRatio = blendAxis( emaGenome.redClusterRatio, raw.redClusterRatio );
                emaGenome.purpleRatio = blendAxis( emaGenome.purpleRatio, raw.purpleRatio );
                emaGenome.yellowRatio = blendAxis( emaGenome.yellowRatio, raw.yellowRatio );
                emaGenome.tunnelOpenness = blendAxis( emaGenome.tunnelOpenness, raw.tunnelOpenness );
                emaGenome.archetypeBias = blendAxis( emaGenome.archetypeBias, raw.archetypeBias );
            }

            // Signature of the learned state (synapse count + quantized genome), never of the
            // tick counter, so identical brains give identical fortresses whatever the timing.
            uint64_t h = splitMix64( static_cast<uint64_t>( brain->activeSynapses() ) );
            const float axes[] = {
                emaGenome.density, emaGenome.armorRatio, emaGenome.redClusterRatio, emaGenome.purpleRatio,
                emaGenome.yellowRatio, emaGenome.tunnelOpenness, emaGenome.archetypeBias,
            };
            for ( const float v : axes )
                h = splitMix64( h ^ quantizeAxis( v ) );
            emaGenome.neuralSignature = ( h != 0u ) ? h : 1ull;
            return emaGenome;
        }

        void openBrain()
        {
            resetSpeedControl();
            resetLevelGenome();
            brain = std::make_unique<BioCore::BioCuratorBrain>( cfg.seed );
            loadBrain();
            updateObservation();
            obsStartup.store( true, std::memory_order_release );
        }

        void enterCooldown( bool numerical ) noexcept
        {
            watchdog.trip( numerical );
            cooldownElapsedMs = 0.0;
            cooldownStart = Clock::now();
        }

        // Leaves Cooldown at the 25 ms floor. After a numerical fault the brain is first reset to
        // the canonical preset (then the last good file is reloaded); the fault latch is cleared
        // only if that state is clean.
        void resumeFromCooldown()
        {
            if ( numericalFault )
            {
                brain->reset( cfg.seed );
                loadBrain();
                const double err = brain->conservationErrorNow();
                if ( std::isfinite( err ) && err <= kConservationLimit )
                    numericalFault = false;
                else
                    watchdog.disable();
            }
            watchdog.finishCooldown();
            resetSpeedControl();
            resetLevelGenome();
            updateObservation();
        }

        // elapsedMs: wall time since the previous drain (0 on the first one).
        bool drain( InputSnapshot& out, double& elapsedMs ) noexcept
        {
            const Clock::time_point now = Clock::now();
            elapsedMs = drainedOnce
                ? std::chrono::duration<double, std::milli>( now - lastDrainAt ).count()
                : 0.0;
            lastDrainAt = now;
            drainedOnce = true;
            const bool fresh = inputBuf.consume( lastInput );
            if ( !fresh )
                decayStaleImpulses( lastInput, elapsedMs );
            out = lastInput;
            out.flags = pendingFlags.exchange( 0u, std::memory_order_acq_rel );
            return fresh;
        }

        // One Curator tick. simulated: use simulatedWallMs instead of the measured wall time and
        // count the cooldown down with it (deterministic tests). fresh: a new snapshot arrived
        // (active play); without one the relief latch is held (pause / countdown). liveElapsedMs:
        // the live worker's wall time since its previous tick (speed-control pacing).
        CuratorAdvice tick( const InputSnapshot& in, double simulatedWallMs, bool simulated, bool fresh, double liveElapsedMs )
        {
            if ( !brain || watchdog.tier() == WatchdogTier::Disabled )
                return publishInactive();

            if ( watchdog.tier() == WatchdogTier::Cooldown )
            {
                if ( !simulated )
                    return publishInactive();
                if ( std::isfinite( simulatedWallMs ) && simulatedWallMs > 0.0 )
                    cooldownElapsedMs += simulatedWallMs;
                if ( cooldownElapsedMs < kCooldownMs )
                    return publishInactive();
                resumeFromCooldown();
                if ( watchdog.tier() == WatchdogTier::Disabled )
                    return publishInactive();
            }

            // Relief latch first, so a life lost during NEWROUND is seen by the next launch. The decay
            // and the streak erosion run on wall time, and only during active play (fresh input).
            const double wallMs = activeTickWallMs( simulated, liveElapsedMs );
            struggleRelief = latchStruggleRelief( struggleRelief, in.flags );
            if ( fresh )
            {
                struggleRelief = decayStruggleRelief( struggleRelief, wallMs );
                if ( isPositiveStreak( in ) )
                    struggleRelief = erodeStreakRelief( struggleRelief, wallMs );
            }
            obsStruggleRelief.store( struggleRelief, std::memory_order_release );

            // Domain check before the step: a non-finite observation never reaches the brain.
            if ( !inputFinite( in ) )
            {
                enterCooldown( false );
                return publishInactive();
            }

            const double bioMs = watchdog.bioMs();
            const Clock::time_point t0 = Clock::now();
            const BioCore::CuratorStepResult res = brain->stepSync( bioMs, toCuratorInput( in ) );
            const double measuredMs = std::chrono::duration<double, std::milli>( Clock::now() - t0 ).count();
            ++ticksRan;

            // Numerical check after the step: conservation and finite outputs.
            const double err = ( std::max )( brain->conservationErrorNow(), res.max_conservation_err ) + injectedFault;
            injectedFault = 0.0;
            if ( !( err <= kConservationLimit ) || !outputFinite( res ) )
            {
                numericalFault = true; // blocks every save of this state
                enterCooldown( true );
                return publishInactive();
            }

            watchdog.onTickCompleted( simulated ? simulatedWallMs : measuredMs );
            if ( watchdog.tier() == WatchdogTier::Cooldown || watchdog.tier() == WatchdogTier::Disabled )
            {
                cooldownElapsedMs = 0.0;
                cooldownStart = Clock::now();
                return publishInactive();
            }

            CuratorAdvice a = baseAdvice();
            a.active = true;
            a.protocolBias = toProtocolBias( res.protocol_vote );
            a.robotTactic = static_cast<RobotTacticHint>( res.robot_tactic );
            a.stagePressureBias = static_cast<float>( std::clamp( res.stage_pressure_bias, -1.0, 1.0 ) );
            a.triggerSlowMoSalience = res.trigger_slowmo_salience;
            a.dominantModulator = static_cast<ModulatorHint>( res.dominant_modulator );
            const float rawTarget = computeTargetBallSpeedScale(
                a.stagePressureBias,
                static_cast<int>( a.protocolBias ),
                static_cast<float>( res.da_level ),
                static_cast<float>( res.ecb_level ),
                struggleRelief );
            smoothedSpeedScale = smoothBallSpeedScale( smoothedSpeedScale, rawTarget, wallMs );
            a.ballSpeedScale = smoothedSpeedScale;
            a.levelGenome = updateLevelGenome( res );
            adviceBuf.publish( a );
            updateObservation();
            return a;
        }

        // The heavy consolidateStep() is skipped while the watchdog reports CPU overload (Cooldown /
        // Disabled); the learned state is still saved on request. A numerical fault blocks both.
        // Returns true when the requested work (consolidation and / or save) was done.
        bool consolidate( bool saveAfter )
        {
            if ( !brain || numericalFault )
                return false;
            const WatchdogTier tierNow = watchdog.tier();
            const bool overloaded = ( tierNow == WatchdogTier::Cooldown || tierNow == WatchdogTier::Disabled );
            if ( !overloaded )
            {
                brain->consolidateStep( kConsolidationBioMs );
                obsConsolidations.fetch_add( 1u, std::memory_order_acq_rel );
            }
            if ( !saveAfter || cfg.brainPath.empty() )
                return !overloaded;
            if ( !brain->saveAtomic( cfg.brainPath ) )
                return false;
            obsSaves.fetch_add( 1u, std::memory_order_acq_rel );
            return true;
        }

        // Final consolidation + save on shutdown (never for an untouched or faulted brain). Under CPU
        // overload the consolidation is skipped but the session's learning is still saved.
        void shutdown() noexcept
        {
            if ( shutdownDone )
                return;
            shutdownDone = true;
            try
            {
                if ( brain && ticksRan > 0u && !numericalFault && !cfg.brainPath.empty() )
                    consolidate( true );
            }
            catch ( const std::exception& )
            {
                // Intentionally empty: out of memory while encoding, the previous file on disk stays valid.
            }
        }

        bool wakePredicate() const noexcept
        {
            return stopRequested || pendingCmd.load( std::memory_order_acquire ) != 0u;
        }

        void workerLoop()
        {
            openBrain();
            const auto period = std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double, std::milli>( kTickPeriodMs ) );
            const auto minYield = std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double, std::milli>( kMinYieldMs ) );
            const auto cooldown = std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double, std::milli>( kCooldownMs ) );
            Clock::time_point next = Clock::now() + period;

            std::unique_lock<std::mutex> lk( mtx );
            for ( ;; )
            {
                const WatchdogTier tierNow = watchdog.tier();
                if ( tierNow == WatchdogTier::Disabled )
                    cv.wait( lk, [ this ] { return wakePredicate(); } );
                else
                    cv.wait_until( lk, ( tierNow == WatchdogTier::Cooldown ) ? cooldownStart + cooldown : next,
                                   [ this ] { return wakePredicate(); } );
                if ( stopRequested )
                    break; // skip any pending tick
                const uint8_t cmd = pendingCmd.exchange( 0u, std::memory_order_acq_rel );
                lk.unlock();

                if ( ( cmd & kCmdConsolidate ) != 0u )
                    consolidate( ( cmd & kCmdSaveAfter ) != 0u );

                const Clock::time_point now = Clock::now();
                if ( watchdog.tier() == WatchdogTier::Cooldown )
                {
                    if ( now >= cooldownStart + cooldown )
                    {
                        resumeFromCooldown();
                        next = now + minYield;
                    }
                }
                else if ( watchdog.tier() != WatchdogTier::Disabled && now >= next )
                {
                    InputSnapshot in {};
                    double elapsedMs = 0.0;
                    const bool fresh = drain( in, elapsedMs );
                    tick( in, 0.0, false, fresh, elapsedMs );
                    const Clock::time_point after = Clock::now();
                    next += period;
                    if ( next < after + minYield )
                        next = after + minYield;
                }
                lk.lock();
            }
        }

        void workerMain() noexcept
        {
            try
            {
                workerLoop();
            }
            catch ( const std::exception& )
            {
                // A failed allocation inside a tick: the interrupted state is never saved.
                numericalFault = true;
                watchdog.disable();
                publishInactive();
                obsStartup.store( true, std::memory_order_release );
                std::unique_lock<std::mutex> lk( mtx );
                cv.wait( lk, [ this ] { return stopRequested; } );
            }
            shutdown();
        }
    };

    BioCuratorBridge::BioCuratorBridge()
        : m_impl( std::make_unique<Impl>() )
    {
    }

    BioCuratorBridge::~BioCuratorBridge()
    {
        stop();
    }

    bool BioCuratorBridge::isAvailable() noexcept
    {
        return true;
    }

    bool BioCuratorBridge::start( const BridgeConfig& cfg )
    {
        if ( m_impl && ( m_impl->running.load( std::memory_order_acquire ) || m_impl->testMode ) )
            return false;
        try
        {
            // A used session (stopped worker, test run) never leaks state into a new one; a pristine
            // Impl keeps what was published before start().
            const bool pristine = m_impl && !m_impl->brain && !m_impl->worker.joinable() && !m_impl->shutdownDone;
            if ( !pristine )
                m_impl = std::make_unique<Impl>();
            m_impl->cfg = cfg;
            Impl* const im = m_impl.get();
            // Published before the worker exists, so the game thread never sees a live worker as
            // stopped (requestConsolidation() / isRunning() right after start()).
            im->running.store( true, std::memory_order_release );
            im->worker = std::thread( [ im ] { im->workerMain(); } );
            return true;
        }
        catch ( const std::exception& )
        {
            if ( m_impl )
                m_impl->running.store( false, std::memory_order_release );
            m_impl.reset();
            return false;
        }
    }

    void BioCuratorBridge::stop() noexcept
    {
        if ( !m_impl )
            return;
        Impl& im = *m_impl;
        if ( im.worker.joinable() )
        {
            {
                std::lock_guard<std::mutex> lk( im.mtx );
                im.stopRequested = true;
            }
            im.cv.notify_all();
            try
            {
                im.worker.join();
            }
            catch ( const std::exception& )
            {
                // Intentionally empty: join() only throws for a non-joinable thread, excluded above.
            }
        }
        else if ( im.testMode )
        {
            im.shutdown();
        }
        im.testMode = false;
        im.running.store( false, std::memory_order_release );
    }

    bool BioCuratorBridge::isRunning() const noexcept
    {
        return m_impl && m_impl->running.load( std::memory_order_acquire );
    }

    void BioCuratorBridge::publishInput( const InputSnapshot& in ) noexcept
    {
        if ( !m_impl )
            return;
        if ( in.flags != 0u )
            m_impl->pendingFlags.fetch_or( in.flags, std::memory_order_release );
        m_impl->inputBuf.publish( in );
    }

    void BioCuratorBridge::raiseFlags( uint8_t flags ) noexcept
    {
        if ( m_impl && flags != 0u )
            m_impl->pendingFlags.fetch_or( flags, std::memory_order_release );
    }

    CuratorAdvice BioCuratorBridge::pollAdvice() noexcept
    {
        if ( !m_impl || ( !m_impl->running.load( std::memory_order_acquire ) && !m_impl->testMode ) )
            return CuratorAdvice {};
        m_impl->adviceBuf.consume( m_impl->lastAdvice );
        return m_impl->lastAdvice;
    }

    void BioCuratorBridge::requestConsolidation( bool saveAfter ) noexcept
    {
        if ( !m_impl || !m_impl->running.load( std::memory_order_acquire ) )
            return;
        {
            std::lock_guard<std::mutex> lk( m_impl->mtx );
            m_impl->pendingCmd.fetch_or( static_cast<uint8_t>( kCmdConsolidate | ( saveAfter ? kCmdSaveAfter : 0u ) ),
                                         std::memory_order_acq_rel );
        }
        m_impl->cv.notify_one();
    }

    WatchdogTier BioCuratorBridge::watchdogTier() const noexcept
    {
        return m_impl ? static_cast<WatchdogTier>( m_impl->obsTier.load( std::memory_order_acquire ) ) : WatchdogTier::Nominal;
    }

    double BioCuratorBridge::bioDurationMs() const noexcept
    {
        return m_impl ? kBioLevelsMs[ m_impl->obsLevel.load( std::memory_order_acquire ) ] : kBioLevelsMs[ 0 ];
    }

    unsigned int BioCuratorBridge::cooldownTrips() const noexcept
    {
        return m_impl ? m_impl->obsTrips.load( std::memory_order_acquire ) : 0u;
    }

    bool BioCuratorBridge::numericalFault() const noexcept
    {
        return m_impl && m_impl->obsFault.load( std::memory_order_acquire );
    }

    BrainLoadStatus BioCuratorBridge::loadStatus() const noexcept
    {
        return m_impl ? static_cast<BrainLoadStatus>( m_impl->obsLoad.load( std::memory_order_acquire ) )
                      : BrainLoadStatus::NotLoaded;
    }

    bool BioCuratorBridge::startupComplete() const noexcept
    {
        return m_impl && m_impl->obsStartup.load( std::memory_order_acquire );
    }

    uint32_t BioCuratorBridge::completedSaves() const noexcept
    {
        return m_impl ? m_impl->obsSaves.load( std::memory_order_acquire ) : 0u;
    }

    uint32_t BioCuratorBridge::completedConsolidations() const noexcept
    {
        return m_impl ? m_impl->obsConsolidations.load( std::memory_order_acquire ) : 0u;
    }

    bool BioCuratorBridge::openForTest( const BridgeConfig& cfg )
    {
        if ( m_impl && m_impl->running.load( std::memory_order_acquire ) )
            return false;
        stop();
        try
        {
            m_impl = std::make_unique<Impl>();
            m_impl->cfg = cfg;
            m_impl->testMode = true;
            m_impl->openBrain();
            return true;
        }
        catch ( const std::exception& )
        {
            m_impl.reset();
            return false;
        }
    }

    CuratorAdvice BioCuratorBridge::stepForTest( const InputSnapshot& in, double simulatedWallMs, bool freshInput )
    {
        if ( !m_impl || !m_impl->testMode )
            return CuratorAdvice {};
        // Mirrors the worker's drain(): a fresh snapshot replaces the held one; a stale tick
        // re-feeds the held one with its impulses faded by the simulated wall time.
        InputSnapshot x {};
        if ( freshInput )
        {
            m_impl->lastInput = in;
            x = in;
        }
        else
        {
            decayStaleImpulses( m_impl->lastInput, simulatedWallMs );
            x = m_impl->lastInput;
        }
        x.flags = static_cast<uint8_t>( in.flags | m_impl->pendingFlags.exchange( 0u, std::memory_order_acq_rel ) );
        return m_impl->tick( x, simulatedWallMs, true, freshInput, 0.0 );
    }

    float BioCuratorBridge::struggleReliefForTest() const noexcept
    {
        return m_impl ? m_impl->obsStruggleRelief.load( std::memory_order_acquire ) : 0.0f;
    }

    bool BioCuratorBridge::consolidateForTest( bool saveAfter )
    {
        return m_impl && m_impl->testMode && m_impl->consolidate( saveAfter );
    }

    bool BioCuratorBridge::drainInputForTest( InputSnapshot& out ) noexcept
    {
        if ( !m_impl || m_impl->running.load( std::memory_order_acquire ) )
            return false;
        double elapsedMs = 0.0;
        return m_impl->drain( out, elapsedMs );
    }

    void BioCuratorBridge::injectConservationFaultForTest( double relativeError ) noexcept
    {
        if ( m_impl && m_impl->testMode )
            m_impl->injectedFault = relativeError;
    }
} // namespace BioCurator

#else // WXFORTRESS_ENABLE_BIOCORE

// Build without BioCore: zero-overhead stub (no thread, no disk I/O, advice always inactive).
namespace BioCurator
{
    struct BioCuratorBridge::Impl
    {
    };

    BioCuratorBridge::BioCuratorBridge() = default;
    BioCuratorBridge::~BioCuratorBridge() = default;

    bool BioCuratorBridge::isAvailable() noexcept { return false; }
    bool BioCuratorBridge::start( const BridgeConfig& ) { return false; }
    void BioCuratorBridge::stop() noexcept {}
    bool BioCuratorBridge::isRunning() const noexcept { return false; }
    void BioCuratorBridge::publishInput( const InputSnapshot& ) noexcept {}
    void BioCuratorBridge::raiseFlags( uint8_t ) noexcept {}
    CuratorAdvice BioCuratorBridge::pollAdvice() noexcept { return CuratorAdvice {}; }
    void BioCuratorBridge::requestConsolidation( bool ) noexcept {}
    WatchdogTier BioCuratorBridge::watchdogTier() const noexcept { return WatchdogTier::Disabled; }
    double BioCuratorBridge::bioDurationMs() const noexcept { return 0.0; }
    unsigned int BioCuratorBridge::cooldownTrips() const noexcept { return 0u; }
    bool BioCuratorBridge::numericalFault() const noexcept { return false; }
    BrainLoadStatus BioCuratorBridge::loadStatus() const noexcept { return BrainLoadStatus::NotLoaded; }
    bool BioCuratorBridge::startupComplete() const noexcept { return false; }
    uint32_t BioCuratorBridge::completedSaves() const noexcept { return 0u; }
    uint32_t BioCuratorBridge::completedConsolidations() const noexcept { return 0u; }
    bool BioCuratorBridge::openForTest( const BridgeConfig& ) { return false; }
    CuratorAdvice BioCuratorBridge::stepForTest( const InputSnapshot&, double, bool ) { return CuratorAdvice {}; }
    float BioCuratorBridge::struggleReliefForTest() const noexcept { return 0.0f; }
    bool BioCuratorBridge::consolidateForTest( bool ) { return false; }
    bool BioCuratorBridge::drainInputForTest( InputSnapshot& ) noexcept { return false; }
    void BioCuratorBridge::injectConservationFaultForTest( double ) noexcept {}
} // namespace BioCurator

#endif // WXFORTRESS_ENABLE_BIOCORE
