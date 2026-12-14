#pragma once

#include <algorithm>
#include <cmath>
#include "Common/MathUtil.hpp"

namespace MusicGain
{
    struct MusicGainConfig
    {
        float normalGain { 0.030f };
        float helpGain { 0.065f };
        float victoryGain { 0.045f };
        float duckedGain { 0.009f };
        float slewPerSec { 0.14f };
        double maxDtSec { 0.1 };
    };

    struct MusicGainState
    {
        bool muted { false };
        bool ducked { false };
        bool inHelpMusic { false };
        bool inVictoryMusic { false };
        double tempDuckRemaining { 0.0 };
        // Curator voice ducking: unlike pause ducking it also lowers the victory music.
        double voiceDuckRemaining { 0.0 };
        float resonanceScale { 1.0f };
        float currentGain { 0.030f };
    };

    inline bool isDuckTimerActive( double remainingSec ) noexcept
    {
        return std::isfinite( remainingSec ) && remainingSec > 0.0;
    }

    inline float computeTargetMusicGain(
        const MusicGainState& state,
        const MusicGainConfig& cfg = {} ) noexcept
    {
        if ( state.muted )
            return 0.0f;
        if ( state.inHelpMusic )
            return cfg.helpGain;

        const bool voiceDuck = isDuckTimerActive( state.voiceDuckRemaining );
        // Pause ducking never lowers the victory music; a Curator voice line does.
        if ( state.inVictoryMusic )
            return voiceDuck ? cfg.duckedGain : cfg.victoryGain;

        if ( state.ducked || isDuckTimerActive( state.tempDuckRemaining ) || voiceDuck )
            return cfg.duckedGain;

        const float scale = std::isfinite( state.resonanceScale )
            ? std::clamp( state.resonanceScale, 0.5f, 1.0f )
            : 1.0f;
        return ( std::max )( cfg.duckedGain, cfg.normalGain * scale );
    }

    inline bool isMusicGainTransitioning(
        const MusicGainState& state,
        const MusicGainConfig& cfg = {} ) noexcept
    {
        const float target = computeTargetMusicGain( state, cfg );
        const bool tempActive = isDuckTimerActive( state.tempDuckRemaining );
        const bool voiceActive = isDuckTimerActive( state.voiceDuckRemaining );
        const bool gainPending = std::isfinite( state.currentGain ) && std::isfinite( target ) &&
            std::abs( target - state.currentGain ) >= 1e-4f;
        return tempActive || voiceActive || gainPending;
    }

    /**
     * Advances the temporary and voice duck timers (non-finite timers are sanitized to 0). Also called
     * while music is stopped, so a track started later never resumes with a stale duck.
     */
    inline void stepDuckTimers(
        MusicGainState& state,
        double dtSec,
        const MusicGainConfig& cfg = {} ) noexcept
    {
        if ( !std::isfinite( state.tempDuckRemaining ) )
            state.tempDuckRemaining = 0.0;
        if ( !std::isfinite( state.voiceDuckRemaining ) )
            state.voiceDuckRemaining = 0.0;
        if ( !MathUtil::isPositiveFinite( dtSec ) )
            return;

        const double clampedDt = ( std::min )( dtSec, cfg.maxDtSec );
        if ( state.tempDuckRemaining > 0.0 )
            state.tempDuckRemaining = ( std::max )( 0.0, state.tempDuckRemaining - clampedDt );
        if ( state.voiceDuckRemaining > 0.0 )
            state.voiceDuckRemaining = ( std::max )( 0.0, state.voiceDuckRemaining - clampedDt );
    }

    inline bool stepMusicGain(
        MusicGainState& state,
        double dtSec,
        const MusicGainConfig& cfg = {} ) noexcept
    {
        // First: sanitizes non-finite duck timers even when dt itself is invalid.
        stepDuckTimers( state, dtSec, cfg );
        if ( !MathUtil::isPositiveFinite( dtSec ) )
            return false;

        const double clampedDt = ( std::min )( dtSec, cfg.maxDtSec );

        const float target = computeTargetMusicGain( state, cfg );
        const float diff = target - state.currentGain;
        if ( std::abs( diff ) < 1e-4f )
            return false;

        const float maxStep = cfg.slewPerSec * static_cast<float>( clampedDt );
        state.currentGain = MathUtil::moveToward( state.currentGain, target, maxStep );
        return true;
    }
} // namespace MusicGain
