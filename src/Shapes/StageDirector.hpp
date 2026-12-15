#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

#include "Common/MathUtil.hpp"


namespace StageDirector
{
    inline constexpr double kHighSpeedCaptureDurationSec = 0.40;
    inline constexpr double kHighSpeedCaptureTimeScale = 0.25;
    inline constexpr unsigned int kHighSpeedMinResonance = 6u;
    inline constexpr double kTelemetryCooldownSec = 6.0;
    // VECTOR CUT: CONFIRMED on the 1st clean Skill Shot of a round (TelemetryState cooldown still applies).
    inline constexpr unsigned int kSkillShotTelemetryThreshold = 1u;

    inline constexpr const char* kHighSpeedCaptureBanner = "HIGH-SPEED CAPTURE";

    struct StageProfile
    {
        float startSpeedBonusPx { 0.0f };
        float levelStartMaxSpeed { 390.0f };
        float capsuleFallScale { 1.0f };
        float magLockDurationSec { 10.0f };
    };

    // Progressive Stage 1 -> N escalation profile (bounded so Stage 10+ stays fair & playable).
    inline StageProfile profileForStage( unsigned short stageIndex0Based ) noexcept
    {
        const unsigned short s6 = ( std::min )( stageIndex0Based, static_cast<unsigned short>( 6u ) );
        const unsigned short s4 = ( std::min )( stageIndex0Based, static_cast<unsigned short>( 4u ) );

        StageProfile p {};
        p.startSpeedBonusPx = static_cast<float>( s6 ) * 15.0f;
        p.levelStartMaxSpeed = 390.0f + static_cast<float>( s4 ) * 20.0f; // 390 .. 470 px/s
        p.capsuleFallScale = 1.0f + static_cast<float>( s4 ) * 0.12f;
        p.magLockDurationSec = ( std::max )( 6.0f, 10.0f - static_cast<float>( stageIndex0Based ) * 1.0f );
        return p;
    }

    inline constexpr float kPressureCapsuleScale = 0.10f;   // capsule fall speed +/-10%
    inline constexpr float kPressureMagLockSec = 1.0f;      // Mag-Lock duration -/+1 s
    inline constexpr float kMagLockMinSec = 5.0f;
    inline constexpr float kMagLockMaxSec = 12.0f;
    inline constexpr unsigned int kBioSalienceMinResonance = 4u;

    // Curator-modulated profile. pressureBias is clamped to [-1, +1]; 0 (or non-finite) gives
    // exactly the 1-arg profile.
    inline StageProfile profileForStage( unsigned short stageIndex0Based, float pressureBias ) noexcept
    {
        StageProfile p = profileForStage( stageIndex0Based );
        const float bias = std::isfinite( pressureBias ) ? std::clamp( pressureBias, -1.0f, 1.0f ) : 0.0f;
        if ( bias == 0.0f )
            return p;
        p.capsuleFallScale *= 1.0f + kPressureCapsuleScale * bias;
        p.magLockDurationSec = std::clamp( p.magLockDurationSec - kPressureMagLockSec * bias, kMagLockMinSec, kMagLockMaxSec );
        return p;
    }

    // Selective HIGH-SPEED CAPTURE gate: triggers only on climactic round finishes so it stays special.
    inline bool shouldTriggerHighSpeedCapture(
        bool newRecordInRound,
        bool lastKillWasChainBlast,
        unsigned int resonanceMultiplier ) noexcept
    {
        return newRecordInRound || lastKillWasChainBlast || ( resonanceMultiplier >= kHighSpeedMinResonance );
    }

    // Curator salience may add a capture, but only on a finish with resonance x4 or more.
    inline bool shouldTriggerHighSpeedCapture(
        bool newRecordInRound,
        bool lastKillWasChainBlast,
        unsigned int resonanceMultiplier,
        bool bioSalience ) noexcept
    {
        return shouldTriggerHighSpeedCapture( newRecordInRound, lastKillWasChainBlast, resonanceMultiplier ) ||
               ( bioSalience && resonanceMultiplier >= kBioSalienceMinResonance );
    }

    // ---- Same-level retry after a breach with lives left: the fortress is kept as it is ----
    // Serve speed of a retry: the stage launch floor (the speed earned before the breach cools down).
    inline float retryLaunchSpeed( float initialLaunchSpeedPx, unsigned short stageIndex0Based ) noexcept
    {
        const float base = ( std::isfinite( initialLaunchSpeedPx ) && initialLaunchSpeedPx > 0.0f ) ? initialLaunchSpeedPx : 0.0f;
        return base + profileForStage( stageIndex0Based ).startSpeedBonusPx;
    }

    // A retry only resumes a level that still has a live brick; otherwise the round is already won
    // and must advance (never a launch that can not finish the level).
    inline bool retryCanResume( std::size_t aliveBricks ) noexcept
    {
        return aliveBricks > 0u;
    }

    // Lives lost on the current level: +1 per same-level retry, cleared on a new level or Game Over.
    struct RoundBreachTracker
    {
        unsigned int breaches { 0u };

        void onRetry() noexcept
        {
            if ( breaches < 0xFFFFu )
                ++breaches;
        }

        void onNewLevel() noexcept
        {
            breaches = 0u;
        }

        bool isCleanSweep() const noexcept
        {
            return breaches == 0u;
        }
    };

    // Round-clear context for the HIGH-SPEED CAPTURE gate (final brick destroyed).
    inline constexpr unsigned int kHighSpeedContextMinResonance = 4u;

    struct HighSpeedCaptureContext
    {
        bool newRecordInRound { false };
        bool lastKillWasChainBlast { false };
        bool lastKillWasReactiveRed { false }; // direct hit on a RED cell (even with no neighbours left)
        unsigned int resonanceMultiplier { 1u };
        unsigned int activeBallCount { 1u };
        unsigned int roundBreaches { 0u };     // lives lost on this level (same-level retries)
    };

    // Climactic round clear: new record, RED finish (chain blast or direct RED hit), resonance x4+,
    // multi-ball clear, or a clean sweep with zero breaches on this level.
    inline bool shouldTriggerHighSpeedCapture( const HighSpeedCaptureContext& ctx ) noexcept
    {
        return ctx.newRecordInRound ||
               ctx.lastKillWasChainBlast || ctx.lastKillWasReactiveRed ||
               ctx.resonanceMultiplier >= kHighSpeedContextMinResonance ||
               ctx.activeBallCount > 1u ||
               ctx.roundBreaches == 0u;
    }

    struct HighSpeedCaptureState
    {
        double remainingSec { 0.0 };

        void trigger() noexcept
        {
            remainingSec = kHighSpeedCaptureDurationSec;
        }

        void reset() noexcept
        {
            remainingSec = 0.0;
        }

        void step( double realDtSec ) noexcept
        {
            if ( !MathUtil::isPositiveFinite( realDtSec ) || remainingSec <= 0.0 )
                return;
            const double dt = ( std::min )( realDtSec, 0.05 );
            remainingSec = ( std::max )( 0.0, remainingSec - dt );
        }

        bool isActive() const noexcept
        {
            return std::isfinite( remainingSec ) && remainingSec > 0.0;
        }

        double timeScale() const noexcept
        {
            return isActive() ? kHighSpeedCaptureTimeScale : 1.0;
        }
    };

    enum class TelemetryEvent : std::uint8_t
    {
        None = 0,
        StageEscalation,
        PlasmaPeak,
        VectorCut,
    };

    inline std::string telemetryText( TelemetryEvent ev, unsigned short stageIndex0Based )
    {
        switch ( ev )
        {
            case TelemetryEvent::StageEscalation:
                return "STAGE " + std::to_string( static_cast<unsigned int>( stageIndex0Based ) + 1u ) + ": ESCALATION";
            case TelemetryEvent::PlasmaPeak:
                return "PLASMA PEAK: OPTIMAL";
            case TelemetryEvent::VectorCut:
                return "VECTOR CUT: CONFIRMED";
            default:
                return {};
        }
    }

    // Concise diegetic AI observer assessment line appended to the post-5th-level report.
    inline std::string finishAssessmentLine( unsigned short completedStage1Based, unsigned int incidents )
    {
        if ( incidents == 0u )
        {
            return ( completedStage1Based >= 2u )
                ? "AI Assessment: Zero breaches at escalated load."
                : "AI Assessment: Zero breaches. Operator nominal.";
        }
        if ( incidents <= 2u )
            return "AI Assessment: Contour stable. Escalation ready.";
        return "AI Assessment: High breach rate. Recalibrate.";
    }

    // Rate-limited Zone 2 telemetry controller: never spams and never overrides high-priority banners.
    struct TelemetryState
    {
        double cooldownRemainingSec { 0.0 };

        void reset() noexcept
        {
            cooldownRemainingSec = 0.0;
        }

        void step( double dtSec ) noexcept
        {
            if ( !MathUtil::isPositiveFinite( dtSec ) || cooldownRemainingSec <= 0.0 )
                return;
            const double dt = ( std::min )( dtSec, 0.1 );
            cooldownRemainingSec = ( std::max )( 0.0, cooldownRemainingSec - dt );
        }

        std::string tryEmit( TelemetryEvent ev, unsigned short stage, bool hasHigherPriorityTransient )
        {
            if ( ev == TelemetryEvent::None || hasHigherPriorityTransient )
                return {};
            if ( std::isfinite( cooldownRemainingSec ) && cooldownRemainingSec > 0.0 )
                return {};

            const std::string msg = telemetryText( ev, stage );
            if ( !msg.empty() )
                cooldownRemainingSec = kTelemetryCooldownSec;
            return msg;
        }
    };
} // namespace StageDirector
