#pragma once

// CuratorVoice: priority / cooldown gate for the pre-baked Curator voice announcements.
//
// Pure C++17 (no OpenAL / wx / GL), so the whole policy is unit-testable headless. SoundManager
// owns one GateState, asks request() whether a clip may start, and polls popReadyPending() every
// frame for clips that were deferred while a blocking SFX (launch siren, countdown, level
// fanfare, breach jingle) was playing.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace CuratorVoice
{
    enum class Id : std::uint8_t
    {
        RobotOn = 0,
        RobotOff,
        Escalation,
        PlasmaPeak,
        VectorCut,
        ProtocolRisk,
        Breach,
        StageNominal,
        StageStable,
        StageRecalibrate,
        Count
    };

    inline constexpr std::size_t kCount = static_cast<std::size_t>( Id::Count );

    enum class Priority : std::uint8_t
    {
        Telemetry = 1, // flavour lines: rate-limited, never interrupt anything
        High = 2,      // direct reactions to the player (autopilot toggle, breach)
        Critical = 3,  // stage verdicts: bypass cooldowns, interrupt any voice
    };

    struct ClipSpec
    {
        const char* filename;
        Priority priority;
        double perClipCooldownSec;
        bool deferIfBlocked;  // queue (1 slot) instead of dropping while a blocking SFX plays
        double pendingTtlSec; // how long a deferred clip may wait before it is discarded
        std::uint8_t maxPlaysPerRound; // 0 = unlimited; reset by GateState::onNewRound()
    };

    struct Config
    {
        double globalCooldownSec { 6.0 };
        double robotToggleCooldownSec { 0.4 };
        double maxDtSec { 0.1 };
    };

    enum class Decision : std::uint8_t
    {
        Drop = 0,
        PlayNow,
        QueuePending,
    };

    inline constexpr std::array<ClipSpec, kCount> kClipSpecs { {
        { "curator_robot_on.ogg", Priority::High, 0.4, false, 0.0, 0u },
        { "curator_robot_off.ogg", Priority::High, 0.4, false, 0.0, 0u },
        { "curator_escalation.ogg", Priority::Telemetry, 4.0, false, 0.0, 0u },
        { "curator_plasma_peak.ogg", Priority::Telemetry, 10.0, false, 0.0, 0u },
        { "curator_vector_cut.ogg", Priority::Telemetry, 10.0, false, 0.0, 0u },
        { "curator_protocol_risk.ogg", Priority::Telemetry, 30.0, false, 0.0, 1u },
        { "curator_breach.ogg", Priority::High, 4.0, true, 4.5, 0u },
        { "curator_stage_nominal.ogg", Priority::Critical, 0.0, true, 6.5, 0u },
        { "curator_stage_stable.ogg", Priority::Critical, 0.0, true, 6.5, 0u },
        { "curator_stage_recalibrate.ogg", Priority::Critical, 0.0, true, 6.5, 0u },
    } };

    constexpr std::size_t indexOf( Id id ) noexcept
    {
        return static_cast<std::size_t>( id );
    }

    constexpr bool isValid( Id id ) noexcept
    {
        return indexOf( id ) < kCount;
    }

    // Out-of-range ids map to the first entry; callers check isValid() first.
    constexpr const ClipSpec& specFor( Id id ) noexcept
    {
        return kClipSpecs[ isValid( id ) ? indexOf( id ) : 0u ];
    }

    constexpr bool isRobotToggle( Id id ) noexcept
    {
        return id == Id::RobotOn || id == Id::RobotOff;
    }

    // Breach jingle (BallLost.wav, 3.35 s) blocks voices only for its loud head: the Breach line then
    // plays over the decaying tail instead of waiting for the whole jingle, so a fast restart no
    // longer outruns it. LevelComplete.wav still blocks for its full length.
    inline constexpr double kBallLostVoiceBlockSec = 1.3;

    // Steps a voice-block countdown. Non-finite or non-positive dt is ignored, dt is clamped to
    // maxDtSec like GateState::step() (one clock for the block and the pending TTL), and a
    // non-finite timer is cleared.
    inline void stepVoiceBlockTimer( double& remainingSec, double dtSec, const Config& cfg = {} ) noexcept
    {
        if ( !std::isfinite( remainingSec ) || remainingSec < 0.0 )
        {
            remainingSec = 0.0;
            return;
        }
        if ( !std::isfinite( dtSec ) || dtSec <= 0.0 )
            return;
        const double maxDt = ( std::isfinite( cfg.maxDtSec ) && cfg.maxDtSec > 0.0 ) ? cfg.maxDtSec : 0.1;
        remainingSec = ( std::max )( 0.0, remainingSec - ( std::min )( dtSec, maxDt ) );
    }

    // Whether the fanfare source blocks Curator voices: LevelComplete.wav for its full length,
    // BallLost.wav only while its voice-block window is open.
    constexpr bool fanfareBlocksVoice( bool fanfarePlaying, bool fanfareIsBallLost, double ballLostBlockRemainingSec ) noexcept
    {
        return fanfarePlaying && ( !fanfareIsBallLost || ballLostBlockRemainingSec > 0.0 );
    }

    // Whether the launch siren / countdown must silence the voice that is playing. Telemetry lines
    // give way; a High (Breach) or Critical (stage verdict) line keeps playing, otherwise a Breach
    // released right as the siren ends would be cut by the first countdown beep of the same frame.
    constexpr bool launchAudioStopsVoice( bool voicePlaying, Priority activePriority ) noexcept
    {
        return voicePlaying && activePriority < Priority::High;
    }

    struct GateState
    {
        double globalCooldownRemaining { 0.0 };
        std::array<double, kCount> clipCooldownRemaining {};
        bool hasPending { false };
        Id pendingId { Id::RobotOn };
        double pendingTtlRemaining { 0.0 };
        Priority activePriority { Priority::Telemetry };
        Id activeId { Id::Count }; // last clip started (meaningful while the voice plays)
        std::array<std::uint8_t, kCount> roundPlayCount {}; // committed plays in this round

        void reset() noexcept
        {
            *this = GateState {};
        }

        // New level / new game: re-arms the per-round budgets only. A deferred clip (e.g. the
        // Breach line queued right before the retry load) and all cooldowns are kept.
        void onNewRound() noexcept
        {
            roundPlayCount.fill( 0u );
        }

        // An out-of-range id is never allowed (no out-of-bounds read of roundPlayCount).
        bool roundCapAllows( Id id, const ClipSpec& spec ) const noexcept
        {
            if ( !isValid( id ) )
                return false;
            return spec.maxPlaysPerRound == 0u || roundPlayCount[ indexOf( id ) ] < spec.maxPlaysPerRound;
        }

        void cancelPending() noexcept
        {
            hasPending = false;
            pendingTtlRemaining = 0.0;
        }

        // Cancels the deferred clip only when its priority is below minKeep: the launch siren and
        // countdown use cancelPendingBelow( Priority::High ) to drop stale telemetry while keeping a
        // Breach line or a Critical stage verdict for when the launch audio clears.
        void cancelPendingBelow( Priority minKeep ) noexcept
        {
            if ( hasPending && specFor( pendingId ).priority < minKeep )
                cancelPending();
        }

        // Advances all timers. Non-finite or non-positive dt is ignored; dt is clamped to maxDtSec.
        void step( double dtSec, const Config& cfg = {} ) noexcept
        {
            if ( !std::isfinite( dtSec ) || dtSec <= 0.0 )
                return;
            const double maxDt = ( std::isfinite( cfg.maxDtSec ) && cfg.maxDtSec > 0.0 ) ? cfg.maxDtSec : 0.1;
            const double dt = ( std::min )( dtSec, maxDt );

            decay( globalCooldownRemaining, dt );
            for ( double& cd : clipCooldownRemaining )
                decay( cd, dt );
            if ( hasPending )
            {
                decay( pendingTtlRemaining, dt );
                if ( pendingTtlRemaining <= 0.0 )
                    cancelPending();
            }
        }

        // Decides what to do with a new announcement. PlayNow commits the clip (cooldowns,
        // active priority): the caller must start it.
        Decision request( Id id, bool voicePlaying, bool blockingSfxPlaying, const Config& cfg = {} ) noexcept
        {
            if ( !isValid( id ) )
                return Decision::Drop;
            const ClipSpec& spec = specFor( id );

            // Budget first: a capped clip must never displace an already pending one.
            if ( !roundCapAllows( id, spec ) )
                return Decision::Drop;
            if ( blockingSfxPlaying )
                return deferOrDrop( id, spec );
            if ( !cooldownAllows( id, spec ) )
                return Decision::Drop;
            if ( voicePlaying && !canInterrupt( id, spec ) )
                return spec.deferIfBlocked ? deferOrDrop( id, spec ) : Decision::Drop;

            if ( hasPending && pendingId == id )
                cancelPending();
            commit( id, cfg );
            return Decision::PlayNow;
        }

        // Releases the deferred clip once nothing blocks it. Returns true (and commits it) when the
        // caller must start outId now. A clip still under cooldown or behind a non-interruptible
        // voice keeps waiting until its TTL runs out.
        bool popReadyPending( bool voicePlaying, bool blockingSfxPlaying, Id& outId, const Config& cfg = {} ) noexcept
        {
            if ( !hasPending || blockingSfxPlaying )
                return false;
            const Id id = pendingId;
            const ClipSpec& spec = specFor( id );
            if ( !cooldownAllows( id, spec ) )
                return false;
            if ( voicePlaying && !canInterrupt( id, spec ) )
                return false;

            cancelPending();
            commit( id, cfg );
            outId = id;
            return true;
        }

        private:
            static void decay( double& value, double dt ) noexcept
            {
                if ( !std::isfinite( value ) )
                {
                    value = 0.0;
                    return;
                }
                if ( value > 0.0 )
                    value = ( std::max )( 0.0, value - dt );
            }

            Decision deferOrDrop( Id id, const ClipSpec& spec ) noexcept
            {
                if ( !spec.deferIfBlocked )
                    return Decision::Drop;
                if ( hasPending && spec.priority < specFor( pendingId ).priority )
                    return Decision::Drop;
                hasPending = true;
                pendingId = id;
                pendingTtlRemaining = spec.pendingTtlSec;
                return Decision::QueuePending;
            }

            bool cooldownAllows( Id id, const ClipSpec& spec ) const noexcept
            {
                if ( !roundCapAllows( id, spec ) )
                    return false;
                const double clipCd = clipCooldownRemaining[ indexOf( id ) ];
                switch ( spec.priority )
                {
                    case Priority::Critical:
                        return true;
                    case Priority::High:
                        return !( clipCd > 0.0 );
                    case Priority::Telemetry:
                        break;
                }
                return !( globalCooldownRemaining > 0.0 ) && !( clipCd > 0.0 );
            }

            bool canInterrupt( Id id, const ClipSpec& spec ) const noexcept
            {
                switch ( spec.priority )
                {
                    case Priority::Critical:
                        return true;
                    case Priority::High:
                        // A quick autopilot reversal replaces the previous toggle line.
                        if ( isRobotToggle( id ) && isRobotToggle( activeId ) )
                            return true;
                        return activePriority == Priority::Telemetry;
                    case Priority::Telemetry:
                        break;
                }
                return false;
            }

            void commit( Id id, const Config& cfg ) noexcept
            {
                const ClipSpec& spec = specFor( id );
                activePriority = spec.priority;
                activeId = id;
                clipCooldownRemaining[ indexOf( id ) ] = spec.perClipCooldownSec;
                std::uint8_t& plays = roundPlayCount[ indexOf( id ) ];
                if ( plays < 255u )
                    ++plays;
                if ( isRobotToggle( id ) )
                    globalCooldownRemaining = ( std::max )( globalCooldownRemaining, cfg.robotToggleCooldownSec );
                if ( spec.priority == Priority::Telemetry || id == Id::Breach )
                    globalCooldownRemaining = ( std::max )( globalCooldownRemaining, cfg.globalCooldownSec );
            }
    };
} // namespace CuratorVoice
