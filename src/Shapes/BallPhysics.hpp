#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

namespace Shapes::Physics
{
    using Vec2 = glm::vec2;
    using glm::dot;
    using glm::length;

    inline float lengthSq( const Vec2& v )
    {
        return dot( v, v );
    }

    inline Vec2 normalizeSafe( const Vec2& v, const Vec2& fallback = { 0.0f, 1.0f } )
    {
        const float len = length( v );
        if ( !std::isfinite( len ) || len <= 1e-6f )
            return fallback;
        return v / len;
    }

    // Axis-aligned box in wxFortress coordinates (Y grows upwards, (x, y) is bottom-left).
    struct Aabb
    {
        float x { 0.0f };
        float y { 0.0f };
        float w { 0.0f };
        float h { 0.0f };

        float left() const { return x; }
        float right() const { return x + w; }
        float bottom() const { return y; }
        float top() const { return y + h; }
        Vec2 center() const { return { x + 0.5f * w, y + 0.5f * h }; }
    };

    struct BallState
    {
        Vec2 center { 0.0f, 0.0f };
        float radius { 8.0f };
        Vec2 vel { 0.0f, 0.0f }; // pixels per second
    };

    struct PaddleState
    {
        Aabb box {};
        float speed { 0.0f }; // signed current horizontal speed (px/s)
    };

    struct BrickItem
    {
        Aabb box {};
        bool alive { true };
        unsigned char hp { 1 };
        unsigned char typeVal { 0 }; // BrickMechanics::kType* (0 = Standard)
    };

    struct ArenaConfig
    {
        float width { 800.0f };
        float height { 600.0f };
        float minSpeed { 60.0f };
        float maxSpeed { 1200.0f };
        float speedStepOnBrick { 1.25f }; // added to |vel| per brick hit (px/s)
        float maxPaddleBounceDeg { 60.0f }; // angle from +Y axis -> [30..150 deg] from +X
        float minAbsSinAngle { 0.1736f }; // ~10 deg minimum vertical slope to prevent horizontal lock
        float paddleAccel { 2200.0f };    // px/s^2
        float paddleMaxSpeed { 750.0f };  // px/s
        float skillShotMinEdgeRatio { 0.45f };    // |u| >= 0.45 on paddle top
        float skillShotMinPaddleVel { 130.0f };   // |effectivePaddleVelX| >= 130 px/s (60 ms peak)
        float skillShotMaxSpinDeg { 12.0f };      // controlled angle bias (clamped to maxPaddleBounceDeg)
        float skillShotSpeedMultiplier { 1.12f }; // +12% burst on deliberate edge cut
        float skillShotMaxSpeed { 520.0f };       // playable speed ceiling for Skill Shot burst
    };

    enum class HitKind : std::uint8_t
    {
        None,
        Wall,
        Paddle,
        Brick
    };

    struct StepEvents
    {
        bool hitWall { false };
        bool hitPaddle { false };
        bool hitPaddleTop { false };
        bool skillShot { false };
        bool ballLost { false };
        Vec2 skillShotPos { 0.0f, 0.0f };
        float skillShotDir { 0.0f };
        float paddleImpactSpeed { 0.0f };
        float wallImpactSpeed { 0.0f };
        std::vector<std::size_t> hitBricks;
    };

    struct SweepHit
    {
        bool hit { false };
        float t { 1.0f };
        Vec2 normal { 0.0f, 0.0f };
        float penetration { 0.0f };
    };

    namespace detail
    {
        constexpr float kEps = 1e-5f;
        constexpr float kPushOut = 1e-3f;

        inline Vec2 computePaddleTopBounceVel(
            float ballCenterX,
            float paddleCenterX,
            float paddleWidth,
            float speed,
            float maxPaddleBounceDeg,
            float effectivePaddleVelX = 0.0f,
            const ArenaConfig* cfg = nullptr,
            bool* outSkillShot = nullptr,
            float* outSkillDir = nullptr )
        {
            const float halfW = ( std::max )( 0.5f * paddleWidth, 1.0f );
            const float u = std::clamp( ( ballCenterX - paddleCenterX ) / halfW, -1.0f, 1.0f );
            const float maxRad = glm::radians( maxPaddleBounceDeg );

            float spinRad = 0.0f;
            float outSpeed = speed;
            bool isSkill = false;
            float skillDir = 0.0f;

            if ( cfg && std::isfinite( effectivePaddleVelX ) && cfg->paddleMaxSpeed > kEps )
            {
                const float clampedVel = std::clamp( effectivePaddleVelX, -cfg->paddleMaxSpeed, cfg->paddleMaxSpeed );
                const float spinNorm = clampedVel / cfg->paddleMaxSpeed;
                spinRad = spinNorm * glm::radians( cfg->skillShotMaxSpinDeg );

                if ( std::fabs( u ) >= cfg->skillShotMinEdgeRatio &&
                     std::fabs( clampedVel ) >= cfg->skillShotMinPaddleVel )
                {
                    isSkill = true;
                    skillDir = ( clampedVel >= 0.0f ) ? 1.0f : -1.0f;
                    const float arenaHi = ( std::max )( cfg->minSpeed, cfg->maxSpeed );
                    const float skillCap = ( std::min )( arenaHi, ( std::max )( speed, cfg->skillShotMaxSpeed ) );
                    outSpeed = std::clamp( speed * cfg->skillShotSpeedMultiplier, cfg->minSpeed, skillCap );
                }
            }

            if ( outSkillShot )
                *outSkillShot = isSkill;
            if ( outSkillDir )
                *outSkillDir = skillDir;

            const float theta = std::clamp( u * maxRad + spinRad, -maxRad, maxRad );
            return { outSpeed * std::sin( theta ), outSpeed * std::cos( theta ) };
        }

        // Static overlap resolution: circle at c with radius r vs AABB b.
        inline SweepHit resolveOverlapCircleAabb( const Vec2& c, float r, const Aabb& b )
        {
            if ( b.w < 0.0f || b.h < 0.0f )
                return {};
            const Vec2 closest = glm::clamp( c, Vec2 { b.left(), b.bottom() }, Vec2 { b.right(), b.top() } );
            const Vec2 diff = c - closest;
            const float distSq = lengthSq( diff );

            if ( distSq >= r * r )
                return {};

            SweepHit res;
            res.hit = true;
            res.t = 0.0f;

            if ( distSq > kEps * kEps )
            {
                const float dist = std::sqrt( distSq );
                res.normal = diff / dist;
                res.penetration = r - dist;
                return res;
            }

            // Circle center is inside the AABB: push out along minimum penetration axis.
            const float dl = c.x - b.left();
            const float dr = b.right() - c.x;
            const float db = c.y - b.bottom();
            const float dt = b.top() - c.y;
            const float minD = std::min( { dl, dr, db, dt } );

            if ( minD == dt )
                res.normal = { 0.0f, 1.0f };
            else if ( minD == db )
                res.normal = { 0.0f, -1.0f };
            else if ( minD == dr )
                res.normal = { 1.0f, 0.0f };
            else
                res.normal = { -1.0f, 0.0f };

            res.penetration = minD + r;
            return res;
        }

        // Ray P(t) = o + t*d vs circle (corner, r), smallest t in [0, 1] with dot(d, normal) < 0.
        inline bool intersectRayCircle( const Vec2& o, const Vec2& d, const Vec2& corner, float r, float& outT, Vec2& outN )
        {
            const Vec2 m = o - corner;
            const float a = dot( d, d );
            if ( a <= kEps * kEps )
                return false;

            const float b = dot( m, d );
            const float c = dot( m, m ) - r * r;
            if ( c <= 0.0f )
                return false; // already overlapping (handled before)

            if ( b >= 0.0f )
                return false; // moving away from corner

            const float disc = b * b - a * c;
            if ( disc < 0.0f )
                return false;

            const float t = ( -b - std::sqrt( disc ) ) / a;
            if ( t < 0.0f || t > 1.0f )
                return false;

            const Vec2 hitPos = o + d * t;
            outT = t;
            outN = normalizeSafe( hitPos - corner );
            return true;
        }

        // Exact swept circle (c0 -> c0 + d, radius r) vs static AABB b (Minkowski sum).
        inline SweepHit sweepCircleAabb( const Vec2& c0, const Vec2& d, float r, const Aabb& b )
        {
            // 1. Check initial overlap first.
            const SweepHit ov = resolveOverlapCircleAabb( c0, r, b );
            if ( ov.hit )
                return ov;

            // 2. Broad-phase slab test against outer expanded AABB [x-r, x+w+r] x [y-r, y+h+r].
            const float exMinX = b.left() - r;
            const float exMaxX = b.right() + r;
            const float exMinY = b.bottom() - r;
            const float exMaxY = b.top() + r;

            float tMin = 0.0f;
            float tMax = 1.0f;

            auto clipAxis = [ & ]( float o, float dir, float mn, float mx ) -> bool {
                if ( std::fabs( dir ) <= kEps )
                    return ( o >= mn && o <= mx );
                float t1 = ( mn - o ) / dir;
                float t2 = ( mx - o ) / dir;
                if ( t1 > t2 )
                    std::swap( t1, t2 );
                tMin = std::max( tMin, t1 );
                tMax = std::min( tMax, t2 );
                return tMin <= tMax;
            };

            if ( !clipAxis( c0.x, d.x, exMinX, exMaxX ) || !clipAxis( c0.y, d.y, exMinY, exMaxY ) )
                return {};

            SweepHit best;
            best.t = 2.0f;

            // 3. Test 4 flat faces of the Minkowski sum.
            auto testVerticalFace = [ & ]( float faceX, float nx ) {
                if ( d.x * nx >= -kEps )
                    return;
                const float t = ( faceX - c0.x ) / d.x;
                if ( t < 0.0f || t > 1.0f || t >= best.t )
                    return;
                const float y = c0.y + d.y * t;
                if ( y >= b.bottom() && y <= b.top() )
                {
                    best.hit = true;
                    best.t = t;
                    best.normal = { nx, 0.0f };
                }
            };

            auto testHorizontalFace = [ & ]( float faceY, float ny ) {
                if ( d.y * ny >= -kEps )
                    return;
                const float t = ( faceY - c0.y ) / d.y;
                if ( t < 0.0f || t > 1.0f || t >= best.t )
                    return;
                const float x = c0.x + d.x * t;
                if ( x >= b.left() && x <= b.right() )
                {
                    best.hit = true;
                    best.t = t;
                    best.normal = { 0.0f, ny };
                }
            };

            testVerticalFace( b.left() - r, -1.0f );
            testVerticalFace( b.right() + r, 1.0f );
            testHorizontalFace( b.bottom() - r, -1.0f );
            testHorizontalFace( b.top() + r, 1.0f );

            // 4. Test 4 rounded corners (circles of radius r centered at each AABB vertex).
            const Vec2 corners[ 4 ] = {
                { b.left(), b.bottom() },
                { b.right(), b.bottom() },
                { b.left(), b.top() },
                { b.right(), b.top() },
            };

            for ( const Vec2& corner : corners )
            {
                float tc = 0.0f;
                Vec2 nc {};
                if ( intersectRayCircle( c0, d, corner, r, tc, nc ) && tc < best.t )
                {
                    best.hit = true;
                    best.t = tc;
                    best.normal = nc;
                }
            }

            return best;
        }

        // Preserve speed magnitude while preventing nearly-horizontal infinite bounce loops.
        inline Vec2 enforceMinVerticalSlope( const Vec2& v, float minAbsSin )
        {
            const float spd = length( v );
            if ( spd <= kEps )
                return v;
            const float minVy = spd * minAbsSin;
            if ( std::fabs( v.y ) >= minVy )
                return v;

            const float signY = ( v.y < 0.0f ) ? -1.0f : 1.0f;
            const float signX = ( v.x < 0.0f ) ? -1.0f : 1.0f;
            const float newVy = signY * minVy;
            const float newVx = signX * std::sqrt( std::max( 0.0f, spd * spd - newVy * newVy ) );
            return { newVx, newVy };
        }

        inline Vec2 scaleSpeed( const Vec2& v, float deltaSpeed, float minSpd, float maxSpd )
        {
            const float spd = length( v );
            if ( spd <= kEps )
                return v;
            const float nextSpd = std::clamp( spd + deltaSpeed, minSpd, maxSpd );
            return v * ( nextSpd / spd );
        }
    } // namespace detail

    // Updates paddle horizontal position with bounded velocity and real dt (seconds).
    // moveDir: -1 = left, 0 = none, +1 = right.
    inline void updatePaddle( PaddleState& paddle, int moveDir, float dtSec, const ArenaConfig& cfg )
    {
        if ( !std::isfinite( dtSec ) || dtSec <= 0.0f )
            return;

        if ( moveDir == 0 )
        {
            paddle.speed = 0.0f;
            return;
        }

        const float sign = ( moveDir < 0 ) ? -1.0f : 1.0f;
        if ( paddle.speed * sign < 0.0f )
            paddle.speed = 0.0f; // instant reversal on direction flip

        paddle.speed = std::clamp( paddle.speed + sign * cfg.paddleAccel * dtSec, -cfg.paddleMaxSpeed, cfg.paddleMaxSpeed );
        paddle.box.x = std::clamp( paddle.box.x + paddle.speed * dtSec, 0.0f, std::max( 0.0f, cfg.width - paddle.box.w ) );
    }

    // Advances ball physics by dtSec using analytical swept-circle CCD (up to kMaxSubsteps).
    // Never throws, never produces NaN, never tunnels even at high speed.
    // Exponentially smoothed effective paddle horizontal velocity (works identically for keyboard, mouse, and --robot).
    inline float smoothPaddleVelX(
        float prevSmoothedVelX,
        float paddleDeltaX,
        float dtSec,
        float paddleMaxSpeed ) noexcept
    {
        const float safeMax = ( std::isfinite( paddleMaxSpeed ) && paddleMaxSpeed > 0.0f ) ? paddleMaxSpeed : 750.0f;
        const float safePrev = std::isfinite( prevSmoothedVelX ) ? std::clamp( prevSmoothedVelX, -safeMax, safeMax ) : 0.0f;
        if ( !std::isfinite( dtSec ) || dtSec <= detail::kEps || !std::isfinite( paddleDeltaX ) )
            return safePrev;

        const float instantVel = std::clamp( paddleDeltaX / dtSec, -safeMax, safeMax );
        constexpr float kTauSec = 0.035f;
        const float alpha = 1.0f - std::exp( -dtSec / kTauSec );
        return std::clamp( safePrev + alpha * ( instantVel - safePrev ), -safeMax, safeMax );
    }

    inline StepEvents stepBall(
        BallState& ball,
        const Aabb& paddle,
        std::vector<BrickItem>& bricks,
        float dtSec,
        const ArenaConfig& cfg,
        float paddleDeltaX = 0.0f,
        float effectivePaddleVelX = std::numeric_limits<float>::quiet_NaN(),
        bool pierceBricks = false )
    {
        StepEvents events;
        if ( !std::isfinite( dtSec ) || dtSec <= 0.0f ||
             !std::isfinite( ball.radius ) || ball.radius <= 0.0f )
            return events;

        // Clamp huge frame hiccups (e.g. window drag) so one frame doesn't jump across the whole screen.
        const float clampedDt = std::min( dtSec, 0.05f );
        const float safePaddleDeltaX = std::isfinite( paddleDeltaX ) ? paddleDeltaX : 0.0f;
        const float paddleVelX = safePaddleDeltaX / clampedDt;
        const float safeMaxPaddleVel = ( std::isfinite( cfg.paddleMaxSpeed ) && cfg.paddleMaxSpeed > 0.0f )
            ? cfg.paddleMaxSpeed
            : 0.0f;
        const float rawSkillVelX = std::isfinite( effectivePaddleVelX ) ? effectivePaddleVelX : paddleVelX;
        const float skillPaddleVelX = std::clamp( rawSkillVelX, -safeMaxPaddleVel, safeMaxPaddleVel );
        float curPaddleX = paddle.x - safePaddleDeltaX;
        float remTime = clampedDt;

        constexpr int kMaxSubsteps = 8;
        constexpr float kSimultaneousTol = 1e-4f;

        for ( int iter = 0; iter < kMaxSubsteps && remTime > 1e-6f; ++iter )
        {
            const Vec2 disp = ball.vel * remTime;
            const float paddleStepX = paddleVelX * remTime;
            const Vec2 relPaddleDisp { disp.x - paddleStepX, disp.y };
            if ( lengthSq( disp ) <= detail::kEps * detail::kEps &&
                 std::fabs( paddleStepX ) <= detail::kEps )
                break;

            HitKind bestKind = HitKind::None;
            float bestT = 2.0f;
            Vec2 bestNormal { 0.0f, 0.0f };
            float bestPen = 0.0f;
            std::size_t bestBrickIdx = std::numeric_limits<std::size_t>::max();

            auto consider = [ & ]( HitKind kind, const SweepHit& h, std::size_t idx ) {
                if ( !h.hit )
                    return;
                if ( h.t < bestT - kSimultaneousTol )
                {
                    bestKind = kind;
                    bestT = h.t;
                    bestNormal = h.normal;
                    bestPen = h.penetration;
                    bestBrickIdx = idx;
                }
            };

            // 1. Arena walls (left, right, top).
            auto checkWall = [ & ]( float coord, float dir, float limit, Vec2 normal ) {
                if ( ( coord - limit ) * ( normal.x + normal.y ) < 0.0f )
                {
                    // Already past wall -> resolve overlap immediately.
                    SweepHit h;
                    h.hit = true;
                    h.t = 0.0f;
                    h.normal = normal;
                    h.penetration = std::fabs( limit - coord );
                    consider( HitKind::Wall, h, 0 );
                    return;
                }
                if ( dir * ( normal.x + normal.y ) >= -detail::kEps )
                    return;
                const float t = ( limit - coord ) / dir;
                if ( t >= 0.0f && t <= 1.0f )
                {
                    SweepHit h;
                    h.hit = true;
                    h.t = t;
                    h.normal = normal;
                    consider( HitKind::Wall, h, 0 );
                }
            };

            checkWall( ball.center.x, disp.x, ball.radius, { 1.0f, 0.0f } );
            checkWall( ball.center.x, disp.x, cfg.width - ball.radius, { -1.0f, 0.0f } );
            checkWall( ball.center.y, disp.y, cfg.height - ball.radius, { 0.0f, -1.0f } );

            // 2. Paddle (relative sweep accounts for rapid horizontal mouse/keyboard paddle movement).
            const Aabb subPaddle { curPaddleX, paddle.y, paddle.w, paddle.h };
            const SweepHit paddleHit = detail::sweepCircleAabb( ball.center, relPaddleDisp, ball.radius, subPaddle );
            consider( HitKind::Paddle, paddleHit, 0 );

            // 3. Alive bricks.
            for ( std::size_t i = 0; i < bricks.size(); ++i )
            {
                if ( !bricks[ i ].alive )
                    continue;
                const SweepHit bh = detail::sweepCircleAabb( ball.center, disp, ball.radius, bricks[ i ].box );
                consider( HitKind::Brick, bh, i );
            }

            if ( bestKind == HitKind::None )
            {
                ball.center = ball.center + disp;
                break;
            }

            // Advance to impact point and push cleanly outside the surface (pierce passes straight through bricks).
            const Vec2 startCenter = ball.center;
            const float hitPaddleX = curPaddleX + paddleStepX * bestT;
            if ( pierceBricks && bestKind == HitKind::Brick )
                ball.center = startCenter + disp * bestT + normalizeSafe( ball.vel, { 0.0f, 1.0f } ) * detail::kPushOut;
            else
                ball.center = startCenter + disp * bestT + bestNormal * ( bestPen + detail::kPushOut );
            curPaddleX = hitPaddleX;
            remTime *= ( 1.0f - bestT );

            if ( bestKind == HitKind::Paddle )
            {
                events.hitPaddle = true;
                const float spd = std::clamp( length( ball.vel ), cfg.minSpeed, cfg.maxSpeed );
                if ( bestNormal.y > 0.15f )
                {
                    events.hitPaddleTop = true;
                    // Top/upper-corner bounce: angle + controlled Skill Shot spin/impulse from effective paddle velocity.
                    const float hitPaddleCenterX = hitPaddleX + 0.5f * paddle.w;
                    bool isSkill = false;
                    float skillDir = 0.0f;
                    ball.vel = detail::computePaddleTopBounceVel(
                        ball.center.x, hitPaddleCenterX, paddle.w, spd, cfg.maxPaddleBounceDeg,
                        skillPaddleVelX, &cfg, &isSkill, &skillDir );
                    if ( ball.center.y < paddle.top() + ball.radius )
                        ball.center.y = paddle.top() + ball.radius + detail::kPushOut;
                    events.paddleImpactSpeed = length( ball.vel );
                    if ( isSkill )
                    {
                        events.skillShot = true;
                        events.skillShotPos = { ball.center.x, paddle.top() };
                        events.skillShotDir = skillDir;
                    }
                }
                else
                {
                    // Side graze of paddle: reflect in the paddle's moving frame so fast sweeps push the ball cleanly.
                    Vec2 relVel { ball.vel.x - paddleVelX, ball.vel.y };
                    if ( dot( relVel, bestNormal ) < 0.0f )
                        relVel = glm::reflect( relVel, bestNormal );
                    Vec2 newVel { relVel.x + paddleVelX, relVel.y };
                    if ( dot( newVel, bestNormal ) <= 0.0f )
                        newVel = bestNormal * spd;
                    ball.vel = detail::enforceMinVerticalSlope(
                        normalizeSafe( newVel, bestNormal ) * spd,
                        cfg.minAbsSinAngle );
                    events.paddleImpactSpeed = length( ball.vel );
                }
            }
            else if ( bestKind == HitKind::Wall )
            {
                events.hitWall = true;
                if ( dot( ball.vel, bestNormal ) < 0.0f )
                    ball.vel = glm::reflect( ball.vel, bestNormal );
                ball.vel = detail::enforceMinVerticalSlope( ball.vel, cfg.minAbsSinAngle );
                events.wallImpactSpeed = length( ball.vel );
            }
            else if ( bestKind == HitKind::Brick )
            {
                // Collect simultaneous brick hits (e.g. ball hitting the seam between two bricks).
                Vec2 combinedNormal = bestNormal;
                std::size_t destroyedThisSubstep = 0u;
                auto damageBrickItem = [ &destroyedThisSubstep, pierceBricks ]( BrickItem& item ) noexcept
                {
                    if ( pierceBricks || item.hp <= 1u )
                    {
                        item.hp = 0u;
                        item.alive = false;
                        ++destroyedThisSubstep;
                    }
                    else
                    {
                        --item.hp;
                    }
                };

                if ( bestBrickIdx < bricks.size() && bricks[ bestBrickIdx ].alive )
                {
                    damageBrickItem( bricks[ bestBrickIdx ] );
                    events.hitBricks.push_back( bestBrickIdx );
                }

                for ( std::size_t i = 0; i < bricks.size(); ++i )
                {
                    if ( i == bestBrickIdx || !bricks[ i ].alive )
                        continue;
                    const SweepHit bh = detail::sweepCircleAabb( startCenter, disp, ball.radius, bricks[ i ].box );
                    if ( bh.hit && std::fabs( bh.t - bestT ) <= kSimultaneousTol )
                    {
                        damageBrickItem( bricks[ i ] );
                        events.hitBricks.push_back( i );
                        combinedNormal = combinedNormal + bh.normal;
                    }
                }

                const Vec2 reflN = normalizeSafe( combinedNormal, bestNormal );
                if ( !pierceBricks && dot( ball.vel, reflN ) < 0.0f )
                    ball.vel = glm::reflect( ball.vel, reflN );

                if ( destroyedThisSubstep > 0u )
                {
                    ball.vel = detail::scaleSpeed(
                        ball.vel,
                        cfg.speedStepOnBrick * static_cast<float>( destroyedThisSubstep ),
                        cfg.minSpeed,
                        cfg.maxSpeed );
                }
                ball.vel = detail::enforceMinVerticalSlope( ball.vel, cfg.minAbsSinAngle );
            }

            // Clamp inside left/right/top walls after push-out so corner hits stay strictly inside arena.
            const float maxCenterX = std::max( ball.radius, cfg.width - ball.radius );
            ball.center.x = std::clamp( ball.center.x, ball.radius, maxCenterX );
            ball.center.y = std::min( ball.center.y, cfg.height - ball.radius );
        }

        // End-of-frame separation: if a fast paddle sweep still overtook the clamped ball speed,
        // resolve overlap cleanly outside the final paddle box.
        const SweepHit endOverlap = detail::resolveOverlapCircleAabb( ball.center, ball.radius, paddle );
        if ( endOverlap.hit )
        {
            events.hitPaddle = true;
            const float spd = std::clamp( length( ball.vel ), cfg.minSpeed, cfg.maxSpeed );
            if ( ball.center.y >= paddle.center().y )
            {
                events.hitPaddleTop = true;
                ball.center.y = paddle.top() + ball.radius + detail::kPushOut;
                bool isSkill = false;
                float skillDir = 0.0f;
                ball.vel = detail::computePaddleTopBounceVel(
                    ball.center.x, paddle.center().x, paddle.w, spd, cfg.maxPaddleBounceDeg,
                    skillPaddleVelX, &cfg, &isSkill, &skillDir );
                events.paddleImpactSpeed = length( ball.vel );
                if ( isSkill )
                {
                    events.skillShot = true;
                    events.skillShotPos = { ball.center.x, paddle.top() };
                    events.skillShotDir = skillDir;
                }
            }
            else
            {
                const float pushDir = ( safePaddleDeltaX >= 0.0f ) ? 1.0f : -1.0f;
                ball.center.x = ( pushDir > 0.0f )
                    ? ( paddle.right() + ball.radius + detail::kPushOut )
                    : ( paddle.left() - ball.radius - detail::kPushOut );
                const float maxCenterX = std::max( ball.radius, cfg.width - ball.radius );
                ball.center.x = std::clamp( ball.center.x, ball.radius, maxCenterX );
                if ( ball.vel.x * pushDir < 0.0f )
                    ball.vel.x = -ball.vel.x;
                events.paddleImpactSpeed = length( ball.vel );
            }
        }

        if ( ball.center.y + ball.radius < 0.0f )
            events.ballLost = true;

        return events;
    }
    // Positions paddle so its horizontal center tracks targetCenterX (e.g. mouse X),
    // clamped strictly within [0, cfg.width - paddle.box.w]. Resets keyboard velocity
    // so keyboard inertia does not fight pointer input. Non-finite inputs are ignored.
    inline void setPaddleTargetX( PaddleState& paddle, float targetCenterX, const ArenaConfig& cfg )
    {
        if ( !std::isfinite( targetCenterX ) )
            return;

        const float maxX = std::max( 0.0f, cfg.width - paddle.box.w );
        paddle.box.x = std::clamp( targetCenterX - 0.5f * paddle.box.w, 0.0f, maxX );
        paddle.speed = 0.0f;
    }


    // Predicts exact horizontal landing coordinate X when the ball descends to targetY,
    // analytically folding left/right wall bounces in O(1).
    inline float predictBallLandingX( const BallState& ball, float targetY, const ArenaConfig& cfg )
    {
        const float minX = ball.radius;
        const float maxX = std::max( minX, cfg.width - ball.radius );
        const float span = maxX - minX;
        if ( span <= detail::kEps || ball.vel.y >= -detail::kEps || ball.center.y <= targetY )
            return std::clamp( ball.center.x, minX, maxX );

        const float t = ( ball.center.y - targetY ) / ( -ball.vel.y );
        const float rawX = ball.center.x + ball.vel.x * t;
        float rel = std::fmod( rawX - minX, 2.0f * span );
        if ( rel < 0.0f )
            rel += 2.0f * span;

        return ( rel <= span ) ? ( minX + rel ) : ( maxX - ( rel - span ) );
    }

    // Computes desired paddle center X for the autonomous robot.
    // Uses inverse paddle bounce geometry (theta = u * maxPaddleBounceDeg) to aim
    // at alive bricks directly or via left/right wall bank shots, preventing vertical loops.
    inline constexpr float kRobotAimOffsetMax = 0.30f;          // Curator Skill Shot hint bound
    inline constexpr float kRobotPreferredTargetBonus = 150.0f; // Curator Red Priority score bonus

    // aimOffsetNorm (Curator Skill Shot hint, clamped to +/-kRobotAimOffsetMax): widens (> 0) or
    // narrows (< 0) the chosen bounce |u| on the paddle. preferredTargetX (Curator Red Priority
    // hint, < 0 = none): bricks in that column score better. Both are ignored while dry-bounce
    // anti-loop steering is active; the defaults give exactly the unhinted target.
    inline float computeRobotTargetX(
        const BallState& ball,
        const Aabb& paddle,
        const std::vector<BrickItem>& bricks,
        const ArenaConfig& cfg,
        unsigned int dryBounces = 0,
        float aimOffsetNorm = 0.0f,
        float preferredTargetX = -1.0f )
    {
        const float halfW = std::max( 0.5f * paddle.w, 1.0f );
        const float minCenter = halfW;
        const float maxCenter = std::max( minCenter, cfg.width - halfW );

        // Compute alive brick centroid for upward pre-positioning & tie-breaking.
        float brickSumX = 0.0f;
        int aliveCount = 0;
        for ( const auto& b : bricks )
        {
            if ( b.alive )
            {
                brickSumX += b.box.center().x;
                ++aliveCount;
            }
        }
        const float bricksMeanX = ( aliveCount > 0 ) ? ( brickSumX / static_cast<float>( aliveCount ) ) : ( 0.5f * cfg.width );

        // While ball moves upward, pre-position smoothly between ball X and remaining brick cluster.
        if ( ball.vel.y >= -detail::kEps )
        {
            const float preX = glm::mix( ball.center.x, bricksMeanX, 0.45f );
            return std::clamp( preX, minCenter, maxCenter );
        }

        const float paddleTopY = paddle.top() + ball.radius;
        const float landX = predictBallLandingX( ball, paddleTopY, cfg );
        const float maxRad = std::max( glm::radians( cfg.maxPaddleBounceDeg ), 0.1f );
        constexpr float kMaxSafeU = 0.80f;

        bool foundTarget = false;
        float bestScore = std::numeric_limits<float>::max();
        float bestU = 0.0f;

        const bool hintsAllowed = ( dryBounces == 0 );
        const float aimOffset = ( hintsAllowed && std::isfinite( aimOffsetNorm ) )
            ? std::clamp( aimOffsetNorm, -kRobotAimOffsetMax, kRobotAimOffsetMax )
            : 0.0f;
        const bool hasPreferred = hintsAllowed && std::isfinite( preferredTargetX ) && preferredTargetX >= 0.0f;

        auto evalCandidate = [ & ]( float tx, float ty, bool isBank, bool preferred ) {
            const float dy = ty - paddleTopY;
            if ( dy <= 1.0f )
                return;
            const float dx = tx - landX;
            const float theta = std::atan2( dx, dy );
            const float u = theta / maxRad;
            if ( std::fabs( u ) > kMaxSafeU )
                return;

            const float dist = std::hypot( dx, dy );
            float score = dist;

            // Normally prefer direct shots; if stuck in dry bounces, prefer bank shots & wider angles.
            if ( dryBounces >= 2 )
            {
                score += isBank ? -120.0f : 60.0f;
                if ( std::fabs( u ) < 0.30f )
                    score += 200.0f;
            }
            else
            {
                if ( isBank )
                    score += 140.0f;
                if ( std::fabs( u ) < 0.08f )
                    score += 45.0f;
            }
            if ( preferred )
                score -= kRobotPreferredTargetBonus;

            if ( score < bestScore )
            {
                bestScore = score;
                bestU = u;
                foundTarget = true;
            }
        };

        const float leftWallX = ball.radius;
        const float rightWallX = cfg.width - ball.radius;

        for ( const auto& b : bricks )
        {
            if ( !b.alive )
                continue;
            const Vec2 bc = b.box.center();
            const bool preferred = hasPreferred && std::fabs( bc.x - preferredTargetX ) <= 0.5f * b.box.w;
            evalCandidate( bc.x, bc.y, false, preferred );
            evalCandidate( 2.0f * leftWallX - bc.x, bc.y, true, preferred );
            evalCandidate( 2.0f * rightWallX - bc.x, bc.y, true, preferred );
        }

        if ( !foundTarget )
        {
            const float side = ( bricksMeanX >= landX ) ? 1.0f : -1.0f;
            bestU = side * 0.35f;
        }
        else if ( dryBounces >= 1 && std::fabs( bestU ) < 0.12f )
        {
            // Break any incipient vertical oscillation.
            const float nudgeSign = ( ( dryBounces % 2 ) == 0 ) ? 1.0f : -1.0f;
            bestU = nudgeSign * 0.38f;
        }

        if ( aimOffset != 0.0f )
        {
            const float widened = std::clamp( std::fabs( bestU ) + aimOffset, 0.0f, kMaxSafeU );
            bestU = ( bestU < 0.0f ) ? -widened : widened;
        }

        // Clamp desired paddle center so the paddle stays inside walls AND still catches landX.
        float desiredCenter = std::clamp( landX - bestU * halfW, minCenter, maxCenter );
        const float maxOffset = kMaxSafeU * halfW;
        desiredCenter = std::clamp( desiredCenter, landX - maxOffset, landX + maxOffset );
        return std::clamp( desiredCenter, minCenter, maxCenter );
    }

    // Moves the robot paddle smoothly toward the computed aiming target, with emergency catch safety.
    inline void updateRobotPaddle(
        PaddleState& paddle,
        const BallState& ball,
        const std::vector<BrickItem>& bricks,
        float dtSec,
        const ArenaConfig& cfg,
        unsigned int dryBounces = 0,
        bool allowEmergencyCatch = true,
        float aimOffsetNorm = 0.0f,
        float preferredTargetX = -1.0f )
    {
        if ( dtSec <= 0.0f )
            return;

        const float halfW = 0.5f * paddle.box.w;
        const float maxLeft = ( std::max )( 0.0f, cfg.width - paddle.box.w );
        const float targetCenter =
            computeRobotTargetX( ball, paddle.box, bricks, cfg, dryBounces, aimOffsetNorm, preferredTargetX );
        const float targetLeft = std::clamp( targetCenter - halfW, 0.0f, maxLeft );

        const float speedBoost = allowEmergencyCatch ? 1.6f : 1.0f;
        const float maxStep = ( cfg.paddleMaxSpeed * speedBoost ) * dtSec;
        const float diff = targetLeft - paddle.box.x;
        if ( std::fabs( diff ) <= maxStep )
            paddle.box.x = targetLeft;
        else
            paddle.box.x += ( diff > 0.0f ? maxStep : -maxStep );

        // Emergency catch guarantee right before impact (disabled during Overheat penalty for honest risk-reward).
        if ( allowEmergencyCatch )
        {
            const float paddleTopY = paddle.box.top() + ball.radius;
            if ( ball.vel.y < -detail::kEps && ball.center.y > paddleTopY )
            {
                const float tti = ( ball.center.y - paddleTopY ) / ( -ball.vel.y );
                if ( tti <= 0.08f )
                    paddle.box.x = targetLeft;
            }
        }

        paddle.box.x = std::clamp( paddle.box.x, 0.0f, maxLeft );
        paddle.speed = 0.0f;
    }
    // ---- Bio-AI Flow-State ball speed control (contact-only, forward-only canonical speed) ----
    // The ball keeps an unscaled canonical baseSpeed; the flying speed is always derived forward
    // from it (LimiterOff boost, then the Bio-AI scale), so no scale is ever divided back out.
    inline constexpr float kBioSpeedScaleMin = 0.78f;
    inline constexpr float kBioSpeedScaleMax = 1.12f;
    inline constexpr float kBioSpeedMaxStepPerBounce = 0.08f;
    // Mirrors AiProtocols::kLimiterSpeedMultiplier (AiProtocols.hpp includes this header and
    // static_asserts the parity).
    inline constexpr float kBioLimiterSpeedMultiplier = 1.18f;

    inline float sanitizeBioSpeedScale( float scale ) noexcept
    {
        if ( !std::isfinite( scale ) )
            return 1.0f;
        return std::clamp( scale, kBioSpeedScaleMin, kBioSpeedScaleMax );
    }

    // Moves the applied scale toward the target by at most maxStep per paddle contact.
    // allowDownward == false (Skill Shot bounce, LimiterOff) keeps an earned peak: no damping.
    inline float stepBioSpeedScaleOnContact(
        float currentScale,
        float targetScale,
        bool allowDownward,
        float maxStep = kBioSpeedMaxStepPerBounce ) noexcept
    {
        const float cur = sanitizeBioSpeedScale( currentScale );
        const float tgt = sanitizeBioSpeedScale( targetScale );
        if ( !allowDownward && tgt < cur )
            return cur;
        const float step = ( std::isfinite( maxStep ) && maxStep > 0.0f ) ? maxStep : kBioSpeedMaxStepPerBounce;
        const float delta = std::clamp( tgt - cur, -step, step );
        return std::clamp( cur + delta, kBioSpeedScaleMin, kBioSpeedScaleMax );
    }

    // Applied scale at a serve under the level-start ceiling: an upward Bio-AI scale is trimmed so
    // that baseSpeed * scale never exceeds max(baseSpeed, ceiling). The result is the scale that
    // stays applied in flight, so a later re-apply (first brick hit) is continuous with the launch.
    inline float launchBioSpeedScale( float baseSpeed, float targetScale, float ceiling ) noexcept
    {
        const float s = sanitizeBioSpeedScale( targetScale );
        if ( !( s > 1.0f ) || !std::isfinite( baseSpeed ) || !( baseSpeed > 0.0f ) || !std::isfinite( ceiling ) )
            return s;
        const float cap = ( std::max )( baseSpeed, ceiling );
        if ( baseSpeed * s <= cap )
            return s;
        return sanitizeBioSpeedScale( cap / baseSpeed );
    }

    namespace detail
    {
        // Same formula as AiProtocols::applyLimiterBoost (kept here to avoid a header cycle).
        inline float limiterBoostedSpeed( float currentSpeed, float minSpeed, float maxSpeed, float limiterCap ) noexcept
        {
            const float safeMin = std::isfinite( minSpeed ) ? ( std::max )( 0.0f, minSpeed ) : 0.0f;
            if ( !std::isfinite( currentSpeed ) || !std::isfinite( maxSpeed ) || !std::isfinite( limiterCap ) )
                return safeMin;
            const float arenaHi = ( std::max )( safeMin, maxSpeed );
            const float clampedCur = std::clamp( currentSpeed, safeMin, arenaHi );
            const float effectiveCap =
                ( std::min )( arenaHi, ( std::max )( clampedCur, ( std::max )( safeMin, limiterCap ) ) );
            return std::clamp( clampedCur * kBioLimiterSpeedMultiplier, safeMin, effectiveCap );
        }
    } // namespace detail

    // ---- Canonical speed ceiling, Bio-AI damping floor and contact-only dry-bounce anti-stall ----
    // Canonical baseSpeed ceiling (same value as ArenaConfig::skillShotMaxSpeed and the PURPLE EM
    // cap). Brick steps, EM surges, Skill Shot bursts and dry-bounce boosts never raise baseSpeed
    // above it; only the LimiterOff boost (AiProtocols::kLimiterMaxSpeed) and the Bio-AI scale
    // derive a faster flying speed, inside effectiveBallSpeed().
    inline constexpr float kCanonicalMaxSpeed = 520.0f;

    // Clamps a canonical baseSpeed to [minSpeed, kCanonicalMaxSpeed] (non-finite -> minSpeed).
    inline float clampCanonicalBaseSpeed( float baseSpeed, float minSpeed ) noexcept
    {
        const float lo = ( std::isfinite( minSpeed ) && minSpeed > 0.0f ) ? ( std::min )( minSpeed, kCanonicalMaxSpeed )
                                                                          : 0.0f;
        if ( !std::isfinite( baseSpeed ) )
            return lo;
        return std::clamp( baseSpeed, lo, kCanonicalMaxSpeed );
    }

    // Downward Bio-AI damping floor: max(225 px/s, 90% of the canonical baseSpeed), so a damped
    // ball never crawls and never loses more than 10% of the speed it earned.
    inline constexpr float kBioDampFloorMinSpeed = 225.0f;
    inline constexpr float kBioDampFloorBaseRatio = 0.90f;

    inline float bioDampFloorSpeed( float baseSpeed ) noexcept
    {
        if ( !std::isfinite( baseSpeed ) || !( baseSpeed > 0.0f ) )
            return kBioDampFloorMinSpeed;
        return ( std::max )( kBioDampFloorMinSpeed, kBioDampFloorBaseRatio * baseSpeed );
    }

    // Dry-bounce anti-stall: consecutive paddle bounces without a brick hit. From the 3rd one on,
    // each paddle-top contact adds a small canonical step (contact-only: the arc in flight stays
    // Newtonian); the 5th one drops a single protocol capsule per dry streak.
    inline constexpr unsigned int kDryBounceBoostMinStreak = 3u;
    inline constexpr float kDryBounceBoostPx = 10.0f;
    inline constexpr unsigned int kDryBounceCapsuleStreak = 5u;
    inline constexpr float kDryBounceCapsuleDropHeightRatio = 0.72f; // upper-centre drop point

    inline float dryBounceBoostedBaseSpeed( float baseSpeed, unsigned int dryBounces, float minSpeed ) noexcept
    {
        const float base = clampCanonicalBaseSpeed( baseSpeed, minSpeed );
        if ( dryBounces < kDryBounceBoostMinStreak )
            return base;
        return clampCanonicalBaseSpeed( base + kDryBounceBoostPx, minSpeed );
    }

    // True once per dry streak, from the 5th dry bounce on, while a capsule slot is free.
    inline bool shouldDropDryBounceCapsule( unsigned int dryBounces, bool droppedThisStreak, std::size_t activeCapsules,
                                            std::size_t maxCapsules ) noexcept
    {
        return dryBounces >= kDryBounceCapsuleStreak && !droppedThisStreak && activeCapsules < maxCapsules;
    }

    // Stall capsule kind: Split while another orb fits, otherwise Overheat / Pierce.
    inline bool dryBounceCapsulePrefersSplit( std::size_t activeBalls, std::size_t maxBalls ) noexcept
    {
        return activeBalls < maxBalls;
    }

    // ---- Skill Shot paddle velocity: recent signed peak over a short rolling window ----
    // A crisp flick that slows right before impact still counts. Allocation-free fixed ring of the
    // smoothed paddle velocity with each sample's dt; the window covers the last 60 ms.
    inline constexpr float kSkillShotPeakWindowSec = 0.060f;

    struct PaddleVelPeakWindow
    {
        static constexpr std::size_t kCapacity = 16u;
        std::array<float, kCapacity> vel {};
        std::array<float, kCapacity> dt {};
        std::size_t head { 0u };  // next write slot
        std::size_t count { 0u };

        void reset() noexcept
        {
            head = 0u;
            count = 0u;
        }

        void push( float velX, float dtSec ) noexcept
        {
            if ( !std::isfinite( velX ) || !std::isfinite( dtSec ) || !( dtSec > 0.0f ) )
                return;
            vel[ head ] = velX;
            dt[ head ] = dtSec;
            head = ( head + 1u ) % kCapacity;
            count = ( std::min )( count + 1u, kCapacity );
        }

        // Signed velocity of largest magnitude among the samples younger than windowSec (the newest
        // sample is age 0). 0 when empty.
        float peak( float windowSec = kSkillShotPeakWindowSec ) const noexcept
        {
            const float window = ( std::isfinite( windowSec ) && windowSec > 0.0f ) ? windowSec : kSkillShotPeakWindowSec;
            float best = 0.0f;
            float age = 0.0f;
            for ( std::size_t k = 0u; k < count; ++k )
            {
                if ( age >= window )
                    break;
                const std::size_t idx = ( head + kCapacity - 1u - k ) % kCapacity;
                if ( std::fabs( vel[ idx ] ) > std::fabs( best ) )
                    best = vel[ idx ];
                age += dt[ idx ];
            }
            return best;
        }
    };

    // Skill Shot paddle velocity: whichever of the live smoothed value and the recent peak is larger
    // in magnitude (a stationary paddle with no recent flick stays 0).
    inline float skillShotPaddleVelX( float smoothedVelX, float recentPeakVelX ) noexcept
    {
        const float s = std::isfinite( smoothedVelX ) ? smoothedVelX : 0.0f;
        const float p = std::isfinite( recentPeakVelX ) ? recentPeakVelX : 0.0f;
        return ( std::fabs( p ) > std::fabs( s ) ) ? p : s;
    }

    // Flying speed derived forward from the canonical baseSpeed. Downward Bio-AI damping never
    // drops below min(preBio, dampFloorSpeed) (see bioDampFloorSpeed()), so the ball never crawls.
    inline float effectiveBallSpeed(
        float baseSpeed,
        bool limiterActive,
        float bioScale,
        float minSpeed,
        float maxSpeed,
        float limiterCap,
        float dampFloorSpeed ) noexcept
    {
        const float safeMin = ( std::isfinite( minSpeed ) && minSpeed > 0.0f ) ? minSpeed : 1.0f;
        const float safeMax = ( std::isfinite( maxSpeed ) && maxSpeed >= safeMin ) ? maxSpeed : safeMin;
        const float safeBase = std::isfinite( baseSpeed ) ? std::clamp( baseSpeed, safeMin, safeMax ) : safeMin;
        const float preBio = limiterActive
            ? detail::limiterBoostedSpeed( safeBase, safeMin, safeMax, limiterCap )
            : safeBase;
        const float s = sanitizeBioSpeedScale( bioScale );
        float scaled = preBio * s;
        if ( s < 1.0f && std::isfinite( dampFloorSpeed ) && dampFloorSpeed > 0.0f )
        {
            const float floorSpd = ( std::min )( preBio, dampFloorSpeed );
            scaled = ( std::max )( scaled, floorSpd );
        }
        return std::clamp( scaled, safeMin, safeMax );
    }
} // namespace Shapes::Physics
