#pragma once

#include <algorithm>
#include <cmath>

#include <glm/vec3.hpp>


namespace PlasmaPhysics
{
    inline constexpr float kReferenceMaxSpeedPxPerSec = 540.0f;
    inline constexpr float kMinWakeSpeedPxPerSec = 35.0f;
    inline constexpr float kTwoPiRad = 6.2831853f;
    inline constexpr float kDegToRad = 0.0174532925f;

    // Normalized flow speed factor s in [0, 1] for bow compression, separation point, and wake stretch.
    inline float normalizedSpeedFactor( float speedPxPerSec ) noexcept
    {
        if ( !std::isfinite( speedPxPerSec ) || speedPxPerSec <= 0.0f )
            return 0.0f;
        return std::clamp( speedPxPerSec / kReferenceMaxSpeedPxPerSec, 0.0f, 1.0f );
    }

    // Boundary-layer separation angle from the leading stagnation point (radians):
    // shifts smoothly aft from ~82 deg (low speed) to ~108 deg (high speed).
    inline float separationAngleRad( float speedFactor ) noexcept
    {
        const float s = std::isfinite( speedFactor ) ? std::clamp( speedFactor, 0.0f, 1.0f ) : 0.0f;
        return ( 82.0f + 26.0f * s ) * kDegToRad;
    }

    // Physical N2/Ar plasma recombination emission spectrum as ionized gas cools (coolT: 0=hot -> 1=cool):
    //   0.00: incandescent blue-white (stagnation bow / fresh ionization core)
    //   0.25: vivid electric cyan-blue (active sheath / separated shear layer)
    //   0.65: deep electric sapphire-blue (recombining near-wake)
    //   1.00: deep indigo-violet afterglow (far-wake de-ionization)
    inline glm::vec3 recombinationRgb( float coolT, float intensity = 1.0f ) noexcept
    {
        const float t = std::isfinite( coolT ) ? std::clamp( coolT, 0.0f, 1.0f ) : 1.0f;
        const float gain = ( std::isfinite( intensity ) && intensity > 0.0f ) ? intensity : 0.0f;

        constexpr glm::vec3 kHot { 0.78f, 0.96f, 1.00f };
        constexpr glm::vec3 kMid { 0.14f, 0.64f, 1.00f };
        constexpr glm::vec3 kSapphire { 0.10f, 0.28f, 0.96f };
        constexpr glm::vec3 kFar { 0.20f, 0.10f, 0.62f };

        auto lerpVec3 = []( const glm::vec3& a, const glm::vec3& b, float u ) noexcept -> glm::vec3
        {
            return a * ( 1.0f - u ) + b * u;
        };

        if ( t < 0.25f )
            return lerpVec3( kHot, kMid, t / 0.25f ) * gain;
        if ( t < 0.65f )
            return lerpVec3( kMid, kSapphire, ( t - 0.25f ) / 0.40f ) * gain;
        return lerpVec3( kSapphire, kFar, ( t - 0.65f ) / 0.35f ) * gain;
    }
} // namespace PlasmaPhysics
