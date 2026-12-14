#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "AiProtocols.hpp"
#include "BallPhysics.hpp"
#include "BrickMechanics.hpp"

using namespace Shapes::Physics;

namespace {

bool isFiniteVec( const Vec2& v )
{
    return std::isfinite( v.x ) && std::isfinite( v.y );
}

class BallPhysicsTest : public ::testing::Test
{
    protected:
        ArenaConfig cfg {};
        Aabb paddle { 350.0f, 15.0f, 100.0f, 16.0f };

        void SetUp() override
        {
            cfg.width = 800.0f;
            cfg.height = 600.0f;
        }
};

} // namespace

TEST_F( BallPhysicsTest, DiagonalHitElongatedBrick )
{
    std::vector<BrickItem> bricks { { Aabb { 200.0f, 300.0f, 100.0f, 20.0f }, true } };
    BallState ball { { 215.0f, 285.0f }, 8.0f, { 0.0f, 300.0f } };
    const auto ev = stepBall( ball, paddle, bricks, 0.05f, cfg );
    EXPECT_EQ( ev.hitBricks.size(), 1u );
    EXPECT_FALSE( bricks[ 0 ].alive );
    EXPECT_LT( ball.vel.y, 0.0f );
    EXPECT_NEAR( ball.vel.x, 0.0f, 1e-3f );
}

TEST_F( BallPhysicsTest, LeftFaceOrientation )
{
    std::vector<BrickItem> bricks { { Aabb { 200.0f, 300.0f, 100.0f, 20.0f }, true } };
    BallState ball { { 185.0f, 310.0f }, 8.0f, { 400.0f, 100.0f } };
    const auto ev = stepBall( ball, paddle, bricks, 0.05f, cfg );
    EXPECT_EQ( ev.hitBricks.size(), 1u );
    EXPECT_LT( ball.vel.x, 0.0f );
    EXPECT_GT( ball.vel.y, 0.0f );
}

TEST_F( BallPhysicsTest, PaddleLeftEdgeBounce )
{
    std::vector<BrickItem> bricks;
    BallState ball { { 360.0f, 45.0f }, 8.0f, { 200.0f, -300.0f } };
    const float spdBefore = length( ball.vel );
    const auto ev = stepBall( ball, paddle, bricks, 0.05f, cfg );
    EXPECT_TRUE( ev.hitPaddle );
    EXPECT_LT( ball.vel.x, 0.0f );
    EXPECT_GT( ball.vel.y, 0.0f );
    EXPECT_NEAR( length( ball.vel ), spdBefore, 1e-2f );
}

TEST_F( BallPhysicsTest, PaddleSideGrazeWhileMovingUp )
{
    std::vector<BrickItem> bricks;
    BallState ball { { 338.0f, 20.0f }, 8.0f, { 250.0f, 100.0f } };
    const auto ev = stepBall( ball, paddle, bricks, 0.05f, cfg );
    EXPECT_TRUE( ev.hitPaddle );
    EXPECT_LT( ball.vel.x, 0.0f );
    EXPECT_TRUE( isFiniteVec( ball.center ) );
    EXPECT_TRUE( isFiniteVec( ball.vel ) );
}

TEST_F( BallPhysicsTest, SimultaneousTopRightCornerHit )
{
    std::vector<BrickItem> bricks;
    BallState ball { { 785.0f, 585.0f }, 8.0f, { 600.0f, 600.0f } };
    const auto ev = stepBall( ball, paddle, bricks, 0.05f, cfg );
    EXPECT_TRUE( ev.hitWall );
    EXPECT_LT( ball.vel.x, 0.0f );
    EXPECT_LT( ball.vel.y, 0.0f );
    EXPECT_LE( ball.center.x, cfg.width - ball.radius + 1e-3f );
    EXPECT_LE( ball.center.y, cfg.height - ball.radius + 1e-3f );
}

TEST_F( BallPhysicsTest, SeamBetweenTwoBricks )
{
    std::vector<BrickItem> bricks {
        { Aabb { 200.0f, 300.0f, 50.0f, 20.0f }, true },
        { Aabb { 250.0f, 300.0f, 50.0f, 20.0f }, true },
    };
    BallState ball { { 250.0f, 285.0f }, 8.0f, { 0.0f, 400.0f } };
    const auto ev = stepBall( ball, paddle, bricks, 0.05f, cfg );
    EXPECT_EQ( ev.hitBricks.size(), 2u );
    EXPECT_FALSE( bricks[ 0 ].alive );
    EXPECT_FALSE( bricks[ 1 ].alive );
    EXPECT_LT( ball.vel.y, 0.0f );
}

TEST_F( BallPhysicsTest, AntiTunnelingAtExtremeSpeed )
{
    std::vector<BrickItem> bricks { { Aabb { 300.0f, 300.0f, 80.0f, 12.0f }, true } };
    BallState ball { { 340.0f, 285.0f }, 6.0f, { 0.0f, 1200.0f } };
    const auto ev = stepBall( ball, paddle, bricks, 0.03f, cfg ); // 36 px in 1 step
    EXPECT_EQ( ev.hitBricks.size(), 1u );
    EXPECT_FALSE( bricks[ 0 ].alive );
    EXPECT_LT( ball.vel.y, 0.0f );
    EXPECT_LT( ball.center.y, 300.0f );
}

TEST_F( BallPhysicsTest, ZeroVelocityAndNormalizeSafety )
{
    const Vec2 n = normalizeSafe( { 0.0f, 0.0f } );
    EXPECT_TRUE( isFiniteVec( n ) );
    EXPECT_NEAR( length( n ), 1.0f, 1e-4f );

    std::vector<BrickItem> bricks;
    BallState ball { { 400.0f, 300.0f }, 8.0f, { 0.0f, 0.0f } };
    (void)stepBall( ball, paddle, bricks, 0.016f, cfg );
    EXPECT_TRUE( isFiniteVec( ball.center ) );
    EXPECT_TRUE( isFiniteVec( ball.vel ) );
    const Vec2 defaultVec;
    EXPECT_FLOAT_EQ( defaultVec.x, 0.0f );
    EXPECT_FLOAT_EQ( defaultVec.y, 0.0f );

    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const Vec2 nNan = normalizeSafe( { nan, 1.0f }, { 0.0f, 1.0f } );
    EXPECT_FLOAT_EQ( nNan.x, 0.0f );
    EXPECT_FLOAT_EQ( nNan.y, 1.0f );
    const Vec2 nInf = normalizeSafe( { inf, 1.0f }, { 0.0f, 1.0f } );
    EXPECT_FLOAT_EQ( nInf.x, 0.0f );
    EXPECT_FLOAT_EQ( nInf.y, 1.0f );
    // On SSE2 float32, 1e30f^2 overflows to +Inf -> fallback {0, 1}; on 32-bit x87
    // 80-bit extended precision it stays finite -> exact unit vector {0.707, 0.707}.
    // Either way normalizeSafe must return a finite unit vector (never NaN/Inf).
    const Vec2 nOverflow = normalizeSafe( { 1e30f, 1e30f }, { 0.0f, 1.0f } );
    EXPECT_TRUE( isFiniteVec( nOverflow ) );
    EXPECT_NEAR( length( nOverflow ), 1.0f, 1e-4f );
    const Vec2 nTiny = normalizeSafe( { 1e-22f, 0.0f }, { 0.0f, 1.0f } );
    EXPECT_FLOAT_EQ( nTiny.x, 0.0f );
    EXPECT_FLOAT_EQ( nTiny.y, 1.0f );
}

TEST_F( BallPhysicsTest, BoundedPaddleAcceleration )
{
    PaddleState ps { paddle, 0.0f };
    for ( int i = 0; i < 200; ++i )
        updatePaddle( ps, +1, 0.016f, cfg );
    EXPECT_LE( ps.speed, cfg.paddleMaxSpeed + 1e-3f );
    EXPECT_LE( ps.box.right(), cfg.width + 1e-3f );
}

TEST_F( BallPhysicsTest, EnduranceSimulation100kTicks )
{
    std::vector<BrickItem> bricks;
    for ( int r = 0; r < 5; ++r )
        for ( int c = 0; c < 8; ++c )
            bricks.push_back( { Aabb { 80.0f + c * 80.0f, 380.0f + r * 28.0f, 76.0f, 22.0f }, true } );

    BallState ball { { 400.0f, 100.0f }, 8.0f, { 220.0f, 280.0f } };
    Aabb botPaddle = paddle;
    bool okAll = true;
    int totalBroken = 0;

    for ( int tick = 0; tick < 100000; ++tick )
    {
        const float offset = std::sin( tick * 0.013f ) * 42.0f;
        botPaddle.x = std::clamp( ball.center.x - 0.5f * botPaddle.w + offset, 0.0f, cfg.width - botPaddle.w );

        const auto ev = stepBall( ball, botPaddle, bricks, 0.016f, cfg );
        totalBroken += static_cast<int>( ev.hitBricks.size() );

        if ( !isFiniteVec( ball.center ) || !isFiniteVec( ball.vel ) )
        {
            okAll = false;
            break;
        }
        if ( ball.center.x < ball.radius - 1e-2f || ball.center.x > cfg.width - ball.radius + 1e-2f ||
             ball.center.y > cfg.height - ball.radius + 1e-2f )
        {
            okAll = false;
            break;
        }
        const float spd = length( ball.vel );
        if ( spd < cfg.minSpeed - 1e-2f || spd > cfg.maxSpeed + 1e-2f )
        {
            okAll = false;
            break;
        }
        if ( ev.ballLost )
        {
            ball.center = { 400.0f, 100.0f };
            ball.vel = { 210.0f, 290.0f };
        }
        if ( totalBroken > 0 && ( tick % 5000 == 0 ) )
        {
            for ( auto& b : bricks )
                b.alive = true;
        }
    }

    EXPECT_TRUE( okAll );
    EXPECT_GT( totalBroken, 50 );
}

TEST_F( BallPhysicsTest, PaddleMouseTrackingCenter )
{
    PaddleState ps { paddle, 300.0f };
    setPaddleTargetX( ps, 250.0f, cfg );
    EXPECT_NEAR( ps.box.x, 200.0f, 1e-3f );
    EXPECT_FLOAT_EQ( ps.speed, 0.0f );
}

TEST_F( BallPhysicsTest, PaddleMouseClampedToWalls )
{
    PaddleState ps { paddle, 0.0f };
    setPaddleTargetX( ps, -50.0f, cfg );
    EXPECT_FLOAT_EQ( ps.box.x, 0.0f );

    setPaddleTargetX( ps, 9999.0f, cfg );
    EXPECT_NEAR( ps.box.right(), cfg.width, 1e-3f );
}

TEST_F( BallPhysicsTest, PaddleMouseNonFiniteIgnored )
{
    PaddleState ps { paddle, 120.0f };
    const float prevX = ps.box.x;
    setPaddleTargetX( ps, std::numeric_limits<float>::quiet_NaN(), cfg );
    EXPECT_FLOAT_EQ( ps.box.x, prevX );
    EXPECT_FLOAT_EQ( ps.speed, 120.0f );
}

TEST_F( BallPhysicsTest, RobotAimsOffCenterFromVerticalDrop )
{
    // Ball falling strictly vertically (vx == 0), brick off to the right -> robot must offset paddle to aim right.
    std::vector<BrickItem> bricks { { Aabb { 580.0f, 380.0f, 60.0f, 20.0f }, true } };
    BallState ball { { 400.0f, 180.0f }, 8.0f, { 0.0f, -300.0f } };
    PaddleState ps { paddle, 0.0f };

    bool hitPaddle = false;
    for ( int tick = 0; tick < 80 && !hitPaddle; ++tick )
    {
        updateRobotPaddle( ps, ball, bricks, 0.016f, cfg, 0 );
        const auto ev = stepBall( ball, ps.box, bricks, 0.016f, cfg );
        if ( ev.hitPaddle )
            hitPaddle = true;
    }

    EXPECT_TRUE( hitPaddle );
    EXPECT_GT( ball.vel.x, 60.0f ); // Steered decisively toward the right brick, NOT vx == 0!
    EXPECT_GT( ball.vel.y, 0.0f );
}

TEST_F( BallPhysicsTest, RobotBreaksStalemateWithBankOrAngle )
{
    // Ball dropping straight down with no brick directly above -> dryBounces triggers angled shot.
    std::vector<BrickItem> bricks { { Aabb { 60.0f, 450.0f, 50.0f, 20.0f }, true } };
    BallState ball { { 400.0f, 200.0f }, 8.0f, { 0.0f, -260.0f } };
    const float targetCenter = computeRobotTargetX( ball, paddle, bricks, cfg, 3 );
    EXPECT_GT( std::fabs( targetCenter - 400.0f ), 8.0f );
}

TEST_F( BallPhysicsTest, RobotClearsMultiRowLevelWithoutStall )
{
    std::vector<BrickItem> bricks;
    for ( int r = 0; r < 3; ++r )
        for ( int c = 0; c < 6; ++c )
            bricks.push_back( { Aabb { 110.0f + c * 95.0f, 380.0f + r * 30.0f, 80.0f, 20.0f }, true } );

    BallState ball { { 400.0f, 120.0f }, 8.0f, { 0.0f, -240.0f } }; // Worst-case strictly vertical start!
    PaddleState ps { paddle, 0.0f };
    unsigned int dryBounces = 0;
    bool ballLost = false;

    for ( int tick = 0; tick < 25000; ++tick )
    {
        updateRobotPaddle( ps, ball, bricks, 0.016f, cfg, dryBounces );
        const auto ev = stepBall( ball, ps.box, bricks, 0.016f, cfg );
        if ( ev.hitPaddle )
            ++dryBounces;
        if ( !ev.hitBricks.empty() )
            dryBounces = 0;
        if ( ev.ballLost )
        {
            ballLost = true;
            break;
        }
        const bool allCleared = std::none_of( bricks.begin(), bricks.end(), []( const BrickItem& b ) { return b.alive; } );
        if ( allCleared )
            break;
    }

    const int remaining = static_cast<int>( std::count_if( bricks.begin(), bricks.end(), []( const BrickItem& b ) { return b.alive; } ) );
    EXPECT_FALSE( ballLost );
    EXPECT_EQ( remaining, 0 );
}

TEST_F( BallPhysicsTest, BrickHitSpeedIncrement125PxPerSec )
{
    EXPECT_FLOAT_EQ( cfg.speedStepOnBrick, 1.25f );

    std::vector<BrickItem> bricks {
        { Aabb { 200.0f, 300.0f, 50.0f, 20.0f }, true },
        { Aabb { 250.0f, 300.0f, 50.0f, 20.0f }, true },
    };
    BallState ball { { 250.0f, 285.0f }, 8.0f, { 0.0f, 187.5f } };
    const float spdBefore = length( ball.vel );
    const auto ev = stepBall( ball, paddle, bricks, 0.1f, cfg );
    EXPECT_EQ( ev.hitBricks.size(), 2u );
    EXPECT_NEAR( length( ball.vel ), spdBefore + 2.0f * 1.25f, 1e-3f );
}

TEST_F( BallPhysicsTest, NonFiniteDtAndNarrowArenaAreSafe )
{
    ArenaConfig cfg;
    BallState ball;
    ball.center = { 100.0f, 100.0f };
    ball.vel = { 200.0f, -200.0f };
    ball.radius = 10.0f;
    Aabb paddle { 80.0f, 20.0f, 80.0f, 16.0f };
    std::vector<BrickItem> bricks;

    const auto evNan = stepBall( ball, paddle, bricks, std::numeric_limits<float>::quiet_NaN(), cfg );
    EXPECT_FALSE( evNan.hitWall );
    EXPECT_FALSE( evNan.hitPaddle );
    EXPECT_FLOAT_EQ( ball.center.x, 100.0f );

    // Narrow arena (width < 2 * radius) must not trigger std::clamp UB
    cfg.width = 10.0f;
    ball.center = { 5.0f, 50.0f };
    ball.vel = { 300.0f, -100.0f };
    stepBall( ball, paddle, bricks, 0.016f, cfg );
    EXPECT_TRUE( std::isfinite( ball.center.x ) );
    EXPECT_TRUE( std::isfinite( ball.center.y ) );
}

TEST_F( BallPhysicsTest, FastHorizontalPaddleSweepCatchesBallWithoutTunneling )
{
    ArenaConfig cfg;
    BallState ball;
    ball.center = { 400.0f, 40.0f };
    ball.vel = { 0.0f, -250.0f };
    ball.radius = 10.0f;
    // Paddle swept rapidly from x=150 to x=550 (crossing x=400 during the frame)
    Aabb paddleEnd { 550.0f, 20.0f, 80.0f, 16.0f };
    std::vector<BrickItem> bricks;

    const auto ev = stepBall( ball, paddleEnd, bricks, 0.016f, cfg, 400.0f );
    EXPECT_TRUE( ev.hitPaddle );
    EXPECT_FALSE( ev.ballLost );
    EXPECT_GT( ball.vel.y, 0.0f );
    EXPECT_FALSE( detail::resolveOverlapCircleAabb( ball.center, ball.radius, paddleEnd ).hit );

    // Side sweep straight onto the ball must push it cleanly outside paddleEnd (no embedding)
    BallState sideBall;
    sideBall.center = { 400.0f, 28.0f };
    sideBall.vel = { 0.0f, -200.0f };
    sideBall.radius = 10.0f;
    Aabb sidePaddleEnd { 370.0f, 20.0f, 80.0f, 16.0f };
    const auto evSide = stepBall( sideBall, sidePaddleEnd, bricks, 0.016f, cfg, 220.0f );
    EXPECT_TRUE( evSide.hitPaddle );
    EXPECT_FALSE( detail::resolveOverlapCircleAabb( sideBall.center, sideBall.radius, sidePaddleEnd ).hit );
}

TEST_F( BallPhysicsTest, BioSpeedContactStep_PeakImmunityAndNonFiniteSafe )
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    // At most +/-0.08 per paddle contact.
    EXPECT_NEAR( stepBioSpeedScaleOnContact( 1.0f, 0.78f, true ), 0.92f, 1e-6f );
    EXPECT_NEAR( stepBioSpeedScaleOnContact( 1.0f, 1.12f, true ), 1.08f, 1e-6f );
    EXPECT_NEAR( stepBioSpeedScaleOnContact( 1.0f, 1.05f, true ), 1.05f, 1e-6f );
    float s = 1.0f;
    for ( int i = 0; i < 10; ++i )
    {
        const float next = stepBioSpeedScaleOnContact( s, 0.78f, true );
        EXPECT_LE( std::fabs( next - s ), kBioSpeedMaxStepPerBounce + 1e-6f );
        s = next;
    }
    EXPECT_NEAR( s, kBioSpeedScaleMin, 1e-6f );

    // Peak immunity: no downward damping (Skill Shot / LimiterOff), upward still allowed.
    EXPECT_EQ( stepBioSpeedScaleOnContact( 1.04f, 0.80f, false ), 1.04f );
    EXPECT_NEAR( stepBioSpeedScaleOnContact( 0.90f, 1.10f, false ), 0.98f, 1e-6f );

    // Non-finite inputs are neutral (1.0), results always inside the bounds.
    EXPECT_EQ( sanitizeBioSpeedScale( nan ), 1.0f );
    EXPECT_EQ( sanitizeBioSpeedScale( inf ), 1.0f );
    EXPECT_EQ( sanitizeBioSpeedScale( -inf ), 1.0f );
    EXPECT_EQ( sanitizeBioSpeedScale( 5.0f ), kBioSpeedScaleMax );
    EXPECT_EQ( sanitizeBioSpeedScale( 0.1f ), kBioSpeedScaleMin );
    EXPECT_EQ( stepBioSpeedScaleOnContact( nan, nan, true ), 1.0f );
    EXPECT_NEAR( stepBioSpeedScaleOnContact( nan, 0.5f, true ), 0.92f, 1e-6f );
    EXPECT_NEAR( stepBioSpeedScaleOnContact( 1.0f, 0.5f, true, nan ), 0.92f, 1e-6f );
    EXPECT_NEAR( stepBioSpeedScaleOnContact( 1.0f, 0.5f, true, -1.0f ), 0.92f, 1e-6f );
    for ( const float cur : { nan, inf, -inf, 0.0f, 0.78f, 1.0f, 1.12f, 3.0f } )
    {
        for ( const float tgt : { nan, inf, -inf, 0.0f, 0.78f, 1.0f, 1.12f, 3.0f } )
        {
            for ( const bool down : { false, true } )
            {
                const float r = stepBioSpeedScaleOnContact( cur, tgt, down );
                EXPECT_TRUE( std::isfinite( r ) );
                EXPECT_GE( r, kBioSpeedScaleMin );
                EXPECT_LE( r, kBioSpeedScaleMax );
            }
        }
    }
}

TEST_F( BallPhysicsTest, CanonicalSpeed_NoClampInversionOrLimiterDrift )
{
    const float minS = cfg.minSpeed;
    const float maxS = cfg.maxSpeed;
    constexpr float kCap = 580.0f;
    constexpr float kFloor = 187.5f;

    // Exact identity at 1.0 without LimiterOff.
    for ( const float base : { 60.0f, 187.5f, 233.3f, 360.0f, 520.0f } )
        EXPECT_EQ( effectiveBallSpeed( base, false, 1.0f, minS, maxS, kCap, kFloor ), base );

    // L1 molasses floor: damping never drops below min(base, 187.5).
    EXPECT_FLOAT_EQ( effectiveBallSpeed( 187.5f, false, 0.78f, minS, maxS, kCap, kFloor ), 187.5f );
    EXPECT_FLOAT_EQ( effectiveBallSpeed( 200.0f, false, 0.78f, minS, maxS, kCap, kFloor ), 187.5f );
    EXPECT_FLOAT_EQ( effectiveBallSpeed( 150.0f, false, 0.78f, minS, maxS, kCap, kFloor ), 150.0f );
    EXPECT_NEAR( effectiveBallSpeed( 360.0f, false, 0.78f, minS, maxS, kCap, kFloor ), 280.8f, 1e-3f );
    EXPECT_NEAR( effectiveBallSpeed( 360.0f, false, 1.12f, minS, maxS, kCap, kFloor ), 403.2f, 1e-3f );

    // LimiterOff: forward boost from the canonical base (x1.18, cap 580) then the Bio-AI scale.
    EXPECT_NEAR( effectiveBallSpeed( 300.0f, true, 1.0f, minS, maxS, kCap, kFloor ), 354.0f, 1e-3f );
    EXPECT_NEAR( effectiveBallSpeed( 520.0f, true, 1.0f, minS, maxS, kCap, kFloor ), 580.0f, 1e-3f );
    EXPECT_NEAR( effectiveBallSpeed( 300.0f, true, 1.12f, minS, maxS, kCap, kFloor ), 354.0f * 1.12f, 1e-2f );

    // Zero drift: sweeping the scale and toggling LimiterOff never changes what base maps to.
    const float base = 333.0f;
    const float ref = effectiveBallSpeed( base, false, 1.0f, minS, maxS, kCap, kFloor );
    const float refLim = effectiveBallSpeed( base, true, 1.0f, minS, maxS, kCap, kFloor );
    float scale = 1.0f;
    for ( int i = 0; i < 400; ++i )
    {
        const float target = ( ( i / 7 ) % 2 == 0 ) ? 0.78f : 1.12f;
        scale = stepBioSpeedScaleOnContact( scale, target, true );
        const bool limiter = ( i % 5 ) < 2;
        const float eff = effectiveBallSpeed( base, limiter, scale, minS, maxS, kCap, kFloor );
        EXPECT_TRUE( std::isfinite( eff ) );
        EXPECT_GE( eff, minS );
        EXPECT_LE( eff, maxS );
    }
    EXPECT_EQ( effectiveBallSpeed( base, false, 1.0f, minS, maxS, kCap, kFloor ), ref );
    EXPECT_EQ( effectiveBallSpeed( base, true, 1.0f, minS, maxS, kCap, kFloor ), refLim );
    EXPECT_NEAR( ref, base, 0.0f );

    // Arena caps.
    EXPECT_EQ( effectiveBallSpeed( 5000.0f, false, 1.12f, minS, 600.0f, kCap, kFloor ), 600.0f );
    EXPECT_EQ( effectiveBallSpeed( 10.0f, false, 0.78f, 60.0f, maxS, kCap, kFloor ), 60.0f );
    EXPECT_EQ( effectiveBallSpeed( std::numeric_limits<float>::quiet_NaN(), false, 1.0f, 60.0f, maxS, kCap, kFloor ), 60.0f );
    EXPECT_EQ( effectiveBallSpeed( 300.0f, false, std::numeric_limits<float>::quiet_NaN(), minS, maxS, kCap, kFloor ), 300.0f );
    // Inverted / non-finite arena bounds never trigger std::clamp UB.
    EXPECT_TRUE( std::isfinite( effectiveBallSpeed( 300.0f, true, 1.1f, 500.0f, 100.0f, kCap, kFloor ) ) );
    EXPECT_TRUE( std::isfinite( effectiveBallSpeed( 300.0f, true, 1.1f, std::numeric_limits<float>::quiet_NaN(),
                                                    std::numeric_limits<float>::infinity(), kCap, kFloor ) ) );
}

TEST_F( BallPhysicsTest, LaunchCeiling_HoldsThroughFirstBrickHit )
{
    const float minS = cfg.minSpeed;
    const float maxS = cfg.maxSpeed;
    constexpr float kCap = 580.0f;
    constexpr float kFloor = 187.5f;
    constexpr float kCeiling = 360.0f; // levelStartMaxSpeed at the start of a level

    // Serve at base 360 after a clean clear (target 1.12): the launch stays at the ceiling and the
    // applied scale is trimmed with it, so the first brick hit only adds the normal step instead of
    // jumping to 361.25 * 1.12 = 404.6 px/s in mid-air.
    for ( const float base : { 300.0f, 330.0f, 360.0f, 420.0f } )
    {
        const float scale = launchBioSpeedScale( base, 1.12f, kCeiling );
        const float launch = effectiveBallSpeed( base, false, scale, minS, maxS, kCap, kFloor );
        EXPECT_LE( launch, ( std::max )( base, kCeiling ) + 1e-3f ) << "base " << base;
        EXPECT_GE( scale, 1.0f );
        EXPECT_LE( scale, kBioSpeedScaleMax );

        const float afterBrick =
            effectiveBallSpeed( base + cfg.speedStepOnBrick, false, scale, minS, maxS, kCap, kFloor );
        EXPECT_GE( afterBrick, launch );
        EXPECT_LE( afterBrick - launch, cfg.speedStepOnBrick * kBioSpeedScaleMax + 1e-3f ) << "base " << base;
    }
    // Below the ceiling the full scale is kept: 300 * 1.12 = 336 <= 360.
    EXPECT_FLOAT_EQ( launchBioSpeedScale( 300.0f, 1.12f, kCeiling ), 1.12f );
    // At or above the ceiling no upward scale survives the serve.
    EXPECT_FLOAT_EQ( launchBioSpeedScale( 360.0f, 1.12f, kCeiling ), 1.0f );
    EXPECT_FLOAT_EQ( launchBioSpeedScale( 420.0f, 1.12f, kCeiling ), 1.0f );
    // Damping and neutral scales are never touched; non-finite inputs stay safe.
    EXPECT_FLOAT_EQ( launchBioSpeedScale( 360.0f, 0.85f, kCeiling ), 0.85f );
    EXPECT_FLOAT_EQ( launchBioSpeedScale( 360.0f, 1.0f, kCeiling ), 1.0f );
    EXPECT_FLOAT_EQ( launchBioSpeedScale( 360.0f, std::numeric_limits<float>::quiet_NaN(), kCeiling ), 1.0f );
    EXPECT_FLOAT_EQ( launchBioSpeedScale( std::numeric_limits<float>::quiet_NaN(), 1.12f, kCeiling ), 1.12f );
    EXPECT_FLOAT_EQ( launchBioSpeedScale( 360.0f, 1.12f, std::numeric_limits<float>::infinity() ), 1.12f );
}

TEST_F( BallPhysicsTest, PredictLandingX_InvariantUnderBioSpeedScale )
{
    std::vector<BrickItem> bricks;
    for ( int c = 0; c < 6; ++c )
        bricks.push_back( { Aabb { 60.0f + 120.0f * static_cast<float>( c ), 500.0f, 60.0f, 20.0f }, true } );

    for ( const Vec2 dir : { Vec2 { 0.35f, -0.94f }, Vec2 { -0.8f, -0.6f }, Vec2 { 0.0f, -1.0f } } )
    {
        BallState ref { { 410.0f, 380.0f }, 8.0f, dir * 300.0f };
        const float paddleTopY = paddle.top() + ref.radius;
        const float landRef = predictBallLandingX( ref, paddleTopY, cfg );
        const float aimRef = computeRobotTargetX( ref, paddle, bricks, cfg, 0 );
        for ( const float bio : { 0.78f, 1.0f, 1.12f } )
        {
            BallState b = ref;
            b.vel = normalizeSafe( ref.vel ) * effectiveBallSpeed( 300.0f, false, bio, cfg.minSpeed, cfg.maxSpeed, 580.0f, 187.5f );
            EXPECT_NEAR( predictBallLandingX( b, paddleTopY, cfg ), landRef, 1e-3f );
            EXPECT_NEAR( computeRobotTargetX( b, paddle, bricks, cfg, 0 ), aimRef, 1e-3f );
        }
    }
}

TEST_F( BallPhysicsTest, CanonicalBaseSpeed_CappedAt520 )
{
    EXPECT_FLOAT_EQ( kCanonicalMaxSpeed, 520.0f );
    EXPECT_FLOAT_EQ( kCanonicalMaxSpeed, cfg.skillShotMaxSpeed );
    EXPECT_FLOAT_EQ( kCanonicalMaxSpeed, BrickMechanics::kEmMaxSpeed );

    EXPECT_FLOAT_EQ( clampCanonicalBaseSpeed( 300.0f, cfg.minSpeed ), 300.0f );
    EXPECT_FLOAT_EQ( clampCanonicalBaseSpeed( 537.5f, cfg.minSpeed ), 520.0f );
    EXPECT_FLOAT_EQ( clampCanonicalBaseSpeed( 1200.0f, cfg.minSpeed ), 520.0f );
    EXPECT_FLOAT_EQ( clampCanonicalBaseSpeed( 10.0f, cfg.minSpeed ), cfg.minSpeed );
    EXPECT_FLOAT_EQ( clampCanonicalBaseSpeed( std::numeric_limits<float>::quiet_NaN(), cfg.minSpeed ), cfg.minSpeed );
    EXPECT_FLOAT_EQ( clampCanonicalBaseSpeed( std::numeric_limits<float>::infinity(), cfg.minSpeed ), cfg.minSpeed );

    // Brick-hit steps and PURPLE EM surges (the leak path that reached 537.5 px/s) never pass 520.
    float base = 500.0f;
    for ( int hit = 0; hit < 40; ++hit )
    {
        base = clampCanonicalBaseSpeed( base + cfg.speedStepOnBrick * 3.0f, cfg.minSpeed );
        base = BrickMechanics::applyEmBoost( base, cfg.minSpeed, kCanonicalMaxSpeed );
        base = clampCanonicalBaseSpeed( base, cfg.minSpeed );
        EXPECT_LE( base, 520.0f );
    }
    EXPECT_FLOAT_EQ( base, 520.0f );

    // Skill Shot burst on the canonical speed: x1.12, capped at 520.
    EXPECT_NEAR( clampCanonicalBaseSpeed( 300.0f * cfg.skillShotSpeedMultiplier, cfg.minSpeed ), 336.0f, 1e-3f );
    EXPECT_FLOAT_EQ( clampCanonicalBaseSpeed( 500.0f * cfg.skillShotSpeedMultiplier, cfg.minSpeed ), 520.0f );

    // LimiterOff stays the only path above 520, inside effectiveBallSpeed() (cap 580).
    EXPECT_NEAR( effectiveBallSpeed( 520.0f, true, 1.0f, cfg.minSpeed, cfg.maxSpeed, AiProtocols::kLimiterMaxSpeed,
                                     bioDampFloorSpeed( 520.0f ) ),
                 AiProtocols::kLimiterMaxSpeed, 1e-3f );
    EXPECT_FLOAT_EQ( effectiveBallSpeed( 520.0f, false, 1.0f, cfg.minSpeed, cfg.maxSpeed, AiProtocols::kLimiterMaxSpeed,
                                         bioDampFloorSpeed( 520.0f ) ),
                     520.0f );
}

TEST_F( BallPhysicsTest, BioDampFloor_225OrNinetyPercentOfBase )
{
    EXPECT_FLOAT_EQ( bioDampFloorSpeed( 245.0f ), 225.0f );
    EXPECT_FLOAT_EQ( bioDampFloorSpeed( 250.0f ), 225.0f );
    EXPECT_FLOAT_EQ( bioDampFloorSpeed( 300.0f ), 270.0f );
    EXPECT_FLOAT_EQ( bioDampFloorSpeed( 520.0f ), 468.0f );
    EXPECT_FLOAT_EQ( bioDampFloorSpeed( std::numeric_limits<float>::quiet_NaN() ), 225.0f );
    EXPECT_FLOAT_EQ( bioDampFloorSpeed( -5.0f ), 225.0f );

    // The strongest Bio-AI damping (0.78) never takes more than 10% off an earned speed, and a
    // 245 px/s serve never drops below 225 px/s.
    const float minS = cfg.minSpeed;
    const float maxS = cfg.maxSpeed;
    for ( const float base : { 245.0f, 300.0f, 400.0f, 520.0f } )
    {
        const float eff = effectiveBallSpeed( base, false, kBioSpeedScaleMin, minS, maxS, 580.0f, bioDampFloorSpeed( base ) );
        EXPECT_GE( eff, ( std::min )( base, ( std::max )( 225.0f, 0.9f * base ) ) - 1e-3f ) << "base " << base;
        EXPECT_LE( eff, base );
    }
    EXPECT_FLOAT_EQ( effectiveBallSpeed( 245.0f, false, 0.78f, minS, maxS, 580.0f, bioDampFloorSpeed( 245.0f ) ), 225.0f );
    EXPECT_FLOAT_EQ( effectiveBallSpeed( 400.0f, false, 0.78f, minS, maxS, 580.0f, bioDampFloorSpeed( 400.0f ) ), 360.0f );
    // Upward scales are untouched by the floor.
    EXPECT_NEAR( effectiveBallSpeed( 300.0f, false, 1.12f, minS, maxS, 580.0f, bioDampFloorSpeed( 300.0f ) ), 336.0f, 1e-3f );
}

TEST_F( BallPhysicsTest, DryBounceBoost_ContactOnlyFromThirdBounceAndCapped )
{
    EXPECT_EQ( kDryBounceBoostMinStreak, 3u );
    EXPECT_FLOAT_EQ( kDryBounceBoostPx, 10.0f );

    // Bounces 1 and 2: no change; from the 3rd dry bounce each contact adds +10 px/s.
    EXPECT_FLOAT_EQ( dryBounceBoostedBaseSpeed( 245.0f, 0u, cfg.minSpeed ), 245.0f );
    EXPECT_FLOAT_EQ( dryBounceBoostedBaseSpeed( 245.0f, 1u, cfg.minSpeed ), 245.0f );
    EXPECT_FLOAT_EQ( dryBounceBoostedBaseSpeed( 245.0f, 2u, cfg.minSpeed ), 245.0f );
    EXPECT_FLOAT_EQ( dryBounceBoostedBaseSpeed( 245.0f, 3u, cfg.minSpeed ), 255.0f );
    EXPECT_FLOAT_EQ( dryBounceBoostedBaseSpeed( 245.0f, 9u, cfg.minSpeed ), 255.0f );

    // A long stall converges on the canonical ceiling and never passes it.
    float base = 245.0f;
    for ( unsigned int bounce = 1u; bounce <= 60u; ++bounce )
    {
        base = dryBounceBoostedBaseSpeed( base, bounce, cfg.minSpeed );
        EXPECT_LE( base, kCanonicalMaxSpeed );
    }
    EXPECT_FLOAT_EQ( base, kCanonicalMaxSpeed );
    EXPECT_FLOAT_EQ( dryBounceBoostedBaseSpeed( 515.0f, 4u, cfg.minSpeed ), 520.0f );
    EXPECT_FLOAT_EQ( dryBounceBoostedBaseSpeed( std::numeric_limits<float>::quiet_NaN(), 4u, cfg.minSpeed ),
                     cfg.minSpeed + kDryBounceBoostPx );

    // Contact-only: between two paddle contacts the free flight keeps its exact speed (no mid-air change).
    std::vector<BrickItem> noBricks;
    BallState ball { { 400.0f, 300.0f }, 8.0f, Vec2 { 0.6f, 0.8f } * 255.0f };
    const Aabb farPaddle { 0.0f, -500.0f, 10.0f, 10.0f };
    for ( int i = 0; i < 240; ++i )
    {
        const StepEvents ev = stepBall( ball, farPaddle, noBricks, 1.0f / 120.0f, cfg );
        EXPECT_FALSE( ev.hitPaddle );
        EXPECT_NEAR( length( ball.vel ), 255.0f, 1e-2f );
    }
}

TEST_F( BallPhysicsTest, DryBounceCapsule_FifthBounceOncePerStreak )
{
    using AiProtocols::kMaxActiveCapsules;
    using AiProtocols::kMaxBalls;
    EXPECT_EQ( kDryBounceCapsuleStreak, 5u );

    // Bounces 1..4: nothing; the 5th drops one capsule.
    for ( unsigned int b = 0u; b < 5u; ++b )
        EXPECT_FALSE( shouldDropDryBounceCapsule( b, false, 0u, kMaxActiveCapsules ) ) << b;
    EXPECT_TRUE( shouldDropDryBounceCapsule( 5u, false, 0u, kMaxActiveCapsules ) );

    // Once per dry streak: the 6th, 7th ... bounce of the same streak never drop another one.
    EXPECT_FALSE( shouldDropDryBounceCapsule( 6u, true, 1u, kMaxActiveCapsules ) );
    EXPECT_FALSE( shouldDropDryBounceCapsule( 12u, true, 0u, kMaxActiveCapsules ) );

    // Every capsule slot taken at the 5th bounce: it drops on the next bounce once a slot frees.
    EXPECT_FALSE( shouldDropDryBounceCapsule( 5u, false, kMaxActiveCapsules, kMaxActiveCapsules ) );
    EXPECT_TRUE( shouldDropDryBounceCapsule( 6u, false, kMaxActiveCapsules - 1u, kMaxActiveCapsules ) );

    // Kind: Split while another orb fits, otherwise Overheat / Pierce.
    EXPECT_TRUE( dryBounceCapsulePrefersSplit( 1u, kMaxBalls ) );
    EXPECT_TRUE( dryBounceCapsulePrefersSplit( kMaxBalls - 1u, kMaxBalls ) );
    EXPECT_FALSE( dryBounceCapsulePrefersSplit( kMaxBalls, kMaxBalls ) );

    // Drop point: upper-centre arena, well above the paddle.
    EXPECT_GT( kDryBounceCapsuleDropHeightRatio, 0.5f );
    EXPECT_LT( kDryBounceCapsuleDropHeightRatio, 1.0f );
}
