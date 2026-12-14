// Headless tests of the tactical robot planner (src/Shapes/RobotTactics.hpp).
// Layouts are asymmetric and assertions directional / tolerant (Win32 x87 vs Linux SSE2).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "AiProtocols.hpp"
#include "BallPhysics.hpp"
#include "BioCuratorBridge.hpp"
#include "BrickMechanics.hpp"
#include "RobotTactics.hpp"

using namespace Shapes::Physics;
using RobotTactics::CapsuleView;
using RobotTactics::DecisionMode;
using RobotTactics::RuntimeContext;
using RobotTactics::TacticalDecision;

namespace
{
    constexpr float kDt = 1.0f / 120.0f;

    ArenaConfig makeCfg()
    {
        ArenaConfig cfg {};
        cfg.width = 800.0f;
        cfg.height = 600.0f;
        return cfg;
    }

    const Aabb kPaddle { 350.0f, 15.0f, 100.0f, 16.0f };

    BrickItem brick( float x, float y, unsigned char type = BrickMechanics::kTypeAqua, unsigned char hp = 1u,
                     float w = 60.0f, float h = 20.0f )
    {
        BrickItem b {};
        b.box = Aabb { x, y, w, h };
        b.alive = true;
        b.hp = hp;
        b.typeVal = type;
        return b;
    }

    CapsuleView capsule( float cx, float bottomY, AiProtocols::ProtocolKind kind )
    {
        CapsuleView c {};
        c.x = cx;
        c.y = bottomY;
        c.kind = kind;
        return c;
    }

    AiProtocols::ProtocolCapsule toCapsule( const CapsuleView& v )
    {
        AiProtocols::ProtocolCapsule c {};
        c.kind = v.kind;
        c.box = Aabb { v.x - 0.5f * v.w, v.y, v.w, v.h };
        c.fallSpeed = v.vy;
        c.active = true;
        return c;
    }

    TacticalDecision plan( const BallState& ball, const Aabb& paddle, const std::vector<BrickItem>& bricks,
                           const std::vector<CapsuleView>& caps, const ArenaConfig& cfg, const RuntimeContext& ctx )
    {
        return RobotTactics::computeTacticalTarget(
            ball, paddle, bricks.data(), bricks.size(), caps.data(), caps.size(), cfg, ctx );
    }

    BioCurator::CuratorAdvice activeAdvice(
        BioCurator::ProtocolBias bias,
        BioCurator::RobotTacticHint tactic = BioCurator::RobotTacticHint::Hold,
        BioCurator::ModulatorHint mod = BioCurator::ModulatorHint::None,
        float pressure = 0.0f )
    {
        BioCurator::CuratorAdvice a {};
        a.active = true;
        a.protocolBias = bias;
        a.robotTactic = tactic;
        a.dominantModulator = mod;
        a.stagePressureBias = pressure;
        return a;
    }

    // Runs the robot + capsule + ball loop and reports whether the capsule was caught and the
    // ball was then still caught on the paddle top (never lost).
    struct CatchOutcome
    {
        bool capsuleCaught { false };
        bool ballCaughtAfter { false };
        bool ballLost { false };
    };

    CatchOutcome simulateCatch( BallState ball, std::vector<BrickItem> bricks, CapsuleView cap, const ArenaConfig& cfg,
                                const RuntimeContext& ctx, int maxTicks = 900 )
    {
        CatchOutcome out {};
        PaddleState ps { kPaddle, 0.0f };
        std::vector<AiProtocols::ProtocolCapsule> caps { toCapsule( cap ) };
        for ( int tick = 0; tick < maxTicks; ++tick )
        {
            std::vector<CapsuleView> views;
            for ( const auto& c : caps )
            {
                CapsuleView v = cap;
                v.x = c.box.center().x;
                v.y = c.box.bottom();
                views.push_back( v );
            }
            const TacticalDecision d = plan( ball, ps.box, bricks, views, cfg, ctx );
            const float prevX = ps.box.x;
            RobotTactics::updateTacticalRobotPaddle( ps, ball, d, kDt, cfg, ctx.allowEmergencyCatch );
            const auto caught = AiProtocols::stepCapsules( caps, ps.box, kDt );
            if ( !caught.empty() )
                out.capsuleCaught = true;
            const auto ev = stepBall( ball, ps.box, bricks, kDt, cfg, ps.box.x - prevX );
            if ( ev.ballLost )
            {
                out.ballLost = true;
                break;
            }
            if ( ev.hitPaddleTop && out.capsuleCaught )
            {
                out.ballCaughtAfter = true;
                break;
            }
        }
        return out;
    }
} // namespace

TEST( RobotTacticsTest, SafeCapsuleCatch )
{
    const ArenaConfig cfg = makeCfg();
    const RuntimeContext ctx {};
    std::vector<BrickItem> bricks;
    for ( int c = 0; c < 5; ++c )
        bricks.push_back( brick( 120.0f + 110.0f * static_cast<float>( c ), 500.0f ) );

    // Ascending ball: a reachable Split capsule is caught and the ball still returns to the paddle.
    {
        const BallState ball { { 400.0f, 150.0f }, 8.0f, { 30.0f, 300.0f } };
        const CapsuleView cap = capsule( 600.0f, 200.0f, AiProtocols::ProtocolKind::Split );
        const TacticalDecision d = plan( ball, kPaddle, bricks, { cap }, cfg, ctx );
        EXPECT_EQ( d.mode, DecisionMode::InterceptCapsule );
        EXPECT_LE( std::fabs( d.targetCenterX - cap.x ), 0.5f * ( kPaddle.w + cap.w ) );
        const CatchOutcome o = simulateCatch( ball, bricks, cap, cfg, ctx );
        EXPECT_TRUE( o.capsuleCaught );
        EXPECT_TRUE( o.ballCaughtAfter );
        EXPECT_FALSE( o.ballLost );
    }

    // High descending ball: plenty of time for a detour.
    {
        const BallState ball { { 400.0f, 560.0f }, 8.0f, { -20.0f, -200.0f } };
        const CapsuleView cap = capsule( 230.0f, 150.0f, AiProtocols::ProtocolKind::MagLock );
        const TacticalDecision d = plan( ball, kPaddle, bricks, { cap }, cfg, ctx );
        EXPECT_EQ( d.mode, DecisionMode::InterceptCapsule );
        const CatchOutcome o = simulateCatch( ball, bricks, cap, cfg, ctx );
        EXPECT_TRUE( o.capsuleCaught );
        EXPECT_TRUE( o.ballCaughtAfter );
        EXPECT_FALSE( o.ballLost );
    }

    // Edge-clamped capsule (next to the wall) and one entirely outside the arena: no UB.
    {
        const BallState ball { { 400.0f, 150.0f }, 8.0f, { 0.0f, 300.0f } };
        const TacticalDecision edge = plan( ball, kPaddle, bricks, { capsule( 4.0f, 120.0f, AiProtocols::ProtocolKind::Split ) }, cfg, ctx );
        EXPECT_EQ( edge.mode, DecisionMode::InterceptCapsule );
        EXPECT_GE( edge.targetCenterX, 0.5f * kPaddle.w - 1e-3f );
        const TacticalDecision outside = plan( ball, kPaddle, bricks, { capsule( -300.0f, 120.0f, AiProtocols::ProtocolKind::Split ) }, cfg, ctx );
        EXPECT_NE( outside.mode, DecisionMode::InterceptCapsule );
        EXPECT_TRUE( std::isfinite( outside.targetCenterX ) );
    }

    // Late / side-grazing ball already at or below the paddle top: timeToLand == 0, no detour.
    {
        const BallState ball { { 420.0f, 35.0f }, 8.0f, { 40.0f, -250.0f } };
        const CapsuleView cap = capsule( 470.0f, 40.0f, AiProtocols::ProtocolKind::Split );
        const TacticalDecision d = plan( ball, kPaddle, bricks, { cap }, cfg, ctx );
        EXPECT_EQ( d.mode, DecisionMode::TrackBallAim );
        EXPECT_LE( std::fabs( d.targetCenterX - 420.0f ), RobotTactics::kMaxSafeU * 0.5f * kPaddle.w + 1e-3f );
    }
}

TEST( RobotTacticsTest, UnsafeCapsuleRejectedForBallSurvival )
{
    ArenaConfig cfg = makeCfg();
    std::vector<BrickItem> bricks { brick( 300.0f, 480.0f ), brick( 520.0f, 500.0f ) };
    const BallState ball { { 400.0f, 150.0f }, 8.0f, { 0.0f, -300.0f } };
    const float landX = predictBallLandingX( ball, kPaddle.top() + ball.radius, cfg );
    const CapsuleView cap = capsule( 700.0f, 60.0f, AiProtocols::ProtocolKind::Split );

    RuntimeContext ctx {};
    TacticalDecision d = plan( ball, kPaddle, bricks, { cap }, cfg, ctx );
    EXPECT_EQ( d.mode, DecisionMode::TrackBallAim );
    EXPECT_LE( std::fabs( d.targetCenterX - landX ), RobotTactics::kMaxSafeU * 0.5f * kPaddle.w + 1e-3f );

    // Overheat: 0.65x paddle speed and no emergency snap -> still rejected.
    ArenaConfig hot = cfg;
    hot.paddleMaxSpeed *= AiProtocols::kOverheatPaddleSpeedScale;
    ctx.allowEmergencyCatch = false;
    d = plan( ball, kPaddle, bricks, { cap }, hot, ctx );
    EXPECT_EQ( d.mode, DecisionMode::TrackBallAim );
    EXPECT_LE( std::fabs( d.targetCenterX - landX ), RobotTactics::kMaxSafeU * 0.5f * kPaddle.w + 1e-3f );

    // Emergency snap (tti <= 0.08 s) goes under the ball, never to a capsule / dodge X.
    for ( const DecisionMode mode : { DecisionMode::InterceptCapsule, DecisionMode::DodgeRiskyCapsule } )
    {
        const BallState late { { 260.0f, kPaddle.top() + 8.0f + 12.0f }, 8.0f, { 0.0f, -300.0f } };
        TacticalDecision fake {};
        fake.mode = mode;
        fake.targetCenterX = 720.0f;
        PaddleState ps { kPaddle, 0.0f };
        RobotTactics::updateTacticalRobotPaddle( ps, late, fake, kDt, cfg, true );
        EXPECT_NEAR( ps.box.center().x, 260.0f, 1.0f );
    }
    // TrackBallAim snaps to its (ball-catching) aim point.
    {
        const BallState late { { 260.0f, kPaddle.top() + 8.0f + 12.0f }, 8.0f, { 0.0f, -300.0f } };
        TacticalDecision aim {};
        aim.mode = DecisionMode::TrackBallAim;
        aim.targetCenterX = 280.0f;
        PaddleState ps { kPaddle, 0.0f };
        RobotTactics::updateTacticalRobotPaddle( ps, late, aim, kDt, cfg, true );
        EXPECT_NEAR( ps.box.center().x, 280.0f, 1e-3f );
    }
}

TEST( RobotTacticsTest, RiskyCapsuleAvoidVsChaseByProtocolBias )
{
    const ArenaConfig cfg = makeCfg();
    std::vector<BrickItem> bricks;
    for ( int c = 0; c < 4; ++c )
        bricks.push_back( brick( 430.0f + 80.0f * static_cast<float>( c ), 500.0f, BrickMechanics::kTypeBlue, 2u ) );
    const BallState ball { { 400.0f, 150.0f }, 8.0f, { 0.0f, 300.0f } };

    RuntimeContext esc {};
    esc.profile = RobotTactics::mapCuratorAdvice( activeAdvice( BioCurator::ProtocolBias::Escalate ), false, 0u );
    ASSERT_GT( esc.profile.weights.riskyCapsuleAppetite, 0.0f );
    RuntimeContext stab {};
    stab.profile = RobotTactics::mapCuratorAdvice( activeAdvice( BioCurator::ProtocolBias::Stabilize ), false, 0u );
    ASSERT_LT( stab.profile.weights.riskyCapsuleAppetite, 0.0f );

    for ( const auto kind : { AiProtocols::ProtocolKind::OverheatPierce, AiProtocols::ProtocolKind::LimiterOff } )
    {
        // Chased under Escalate when it is safe.
        const CapsuleView far = capsule( 640.0f, 200.0f, kind );
        const TacticalDecision chase = plan( ball, kPaddle, bricks, { far }, cfg, esc );
        EXPECT_EQ( chase.mode, DecisionMode::InterceptCapsule );
        const TacticalDecision ignore = plan( ball, kPaddle, bricks, { far }, cfg, stab );
        EXPECT_NE( ignore.mode, DecisionMode::InterceptCapsule );

        // Under Stabilize a risky capsule falling onto the nominal position is actively dodged.
        const float preX = glm::mix( ball.center.x, 550.0f, 0.45f );
        const CapsuleView onTop = capsule( preX, 150.0f, kind );
        const TacticalDecision dodge = plan( ball, kPaddle, bricks, { onTop }, cfg, stab );
        EXPECT_EQ( dodge.mode, DecisionMode::DodgeRiskyCapsule );
        EXPECT_GE( std::fabs( dodge.targetCenterX - onTop.x ), 0.5f * ( kPaddle.w + onTop.w ) );
        const CatchOutcome o = simulateCatch( ball, bricks, onTop, cfg, stab, 700 );
        EXPECT_FALSE( o.capsuleCaught );
        EXPECT_FALSE( o.ballLost );

        // Unsafe dodge (ball about to land right under the capsule): aborted, the ball wins.
        const BallState fast { { 400.0f, 110.0f }, 8.0f, { 0.0f, -320.0f } };
        const CapsuleView inPath = capsule( 400.0f, 40.0f, kind );
        const TacticalDecision abort = plan( fast, kPaddle, bricks, { inPath }, cfg, stab );
        EXPECT_EQ( abort.mode, DecisionMode::TrackBallAim );
        EXPECT_LE( std::fabs( abort.targetCenterX - 400.0f ), RobotTactics::kMaxSafeU * 0.5f * kPaddle.w + 1e-3f );
    }
}

TEST( RobotTacticsTest, RedChainBlastClusterBeatsIsolatedNearerBrick )
{
    const ArenaConfig cfg = makeCfg();
    std::vector<BrickItem> bricks;
    // Isolated standard brick, much nearer, on the right.
    bricks.push_back( brick( 520.0f, 250.0f ) );
    const int isolatedIdx = 0;
    // RED cell (bottom center of a cluster) on the left + 4 neighbours + a secondary RED with its own.
    const int redIdx = static_cast<int>( bricks.size() );
    bricks.push_back( brick( 200.0f, 420.0f, BrickMechanics::kTypeRed ) );
    bricks.push_back( brick( 140.0f, 420.0f ) );
    bricks.push_back( brick( 260.0f, 420.0f, BrickMechanics::kTypeRed ) ); // secondary RED
    bricks.push_back( brick( 140.0f, 442.0f ) );
    bricks.push_back( brick( 200.0f, 442.0f, BrickMechanics::kTypeYellow ) );
    bricks.push_back( brick( 320.0f, 442.0f ) ); // only in range of the secondary RED
    bricks.push_back( brick( 320.0f, 420.0f ) );

    const BallState ball { { 400.0f, 300.0f }, 8.0f, { 0.0f, -260.0f } };
    const TacticalDecision d = plan( ball, kPaddle, bricks, {}, cfg, RuntimeContext {} );
    EXPECT_EQ( d.mode, DecisionMode::TrackBallAim );
    EXPECT_NE( d.bestShot.firstBrickIdx, isolatedIdx );
    EXPECT_GE( d.bestShot.blastKills, 4 );
    EXPECT_TRUE( d.bestShot.secondaryChain );
    EXPECT_LT( d.chosenU, 0.0f ); // aims left at the cluster
    EXPECT_TRUE( d.bestShot.firstBrickIdx == redIdx || d.bestShot.firstBrickIdx == redIdx + 2 );
}

TEST( RobotTacticsTest, CeilingTunnelShotSelection )
{
    const ArenaConfig cfg = makeCfg();
    std::vector<BrickItem> bricks;
    // Two solid rows with an open column (x in [540, 720)) straight to the ceiling.
    for ( int row = 0; row < 2; ++row )
    {
        for ( int c = 0; c < 13; ++c )
        {
            const float x = 20.0f + 60.0f * static_cast<float>( c );
            if ( x >= 540.0f && x < 720.0f )
                continue;
            bricks.push_back( brick( x, 420.0f + 30.0f * static_cast<float>( row ) ) );
        }
    }
    const BallState ball { { 400.0f, 300.0f }, 8.0f, { 0.0f, -260.0f } };
    const TacticalDecision d = plan( ball, kPaddle, bricks, {}, cfg, RuntimeContext {} );
    EXPECT_TRUE( d.bestShot.reachesRoof );
    EXPECT_GT( d.chosenU, 0.0f );
    EXPECT_GT( d.bestShot.score, 200.0f );

    // Side-wall hits above the bricks reflect horizontally (then reach the ceiling).
    RobotTactics::detail::BrickTable table {};
    RobotTactics::detail::buildBrickTable( bricks.data(), bricks.size(), 8.0f, cfg, table );
    const auto tr = RobotTactics::detail::traceRay( { 700.0f, 500.0f }, { 0.8f, 0.6f }, table, cfg, 8.0f, false );
    EXPECT_EQ( tr.wallBounces, 1 );
    EXPECT_TRUE( tr.reachesRoof );
    EXPECT_EQ( tr.roofDownHit, tr.hitCount > 0 );
    // And the reflected downward segment scores bricks from above.
    const auto down = RobotTactics::detail::traceRay( { 100.0f, 500.0f }, { 0.0f, 1.0f }, table, cfg, 8.0f, false );
    EXPECT_TRUE( down.reachesRoof );
    EXPECT_EQ( down.hitCount, 1 );
    EXPECT_TRUE( down.roofDownHit );
}

TEST( RobotTacticsTest, LineOfSightOcclusionBlocksHiddenRed )
{
    const ArenaConfig cfg = makeCfg();
    std::vector<BrickItem> bricks;
    // Wall-to-wall intact 2-HP BLUE shield: no 0/1/2-bounce bank shot can sneak around it.
    for ( int c = 0; c < 20; ++c )
        bricks.push_back( brick( 40.0f * static_cast<float>( c ), 330.0f, BrickMechanics::kTypeBlue, 2u, 40.0f, 20.0f ) );
    // Hidden RED cluster above the shield (would be worth far more if it were visible).
    const std::size_t hiddenBegin = bricks.size();
    for ( int c = 0; c < 4; ++c )
        bricks.push_back( brick( 100.0f + 60.0f * static_cast<float>( c ), 420.0f, BrickMechanics::kTypeRed ) );
    for ( int c = 0; c < 4; ++c )
        bricks.push_back( brick( 100.0f + 60.0f * static_cast<float>( c ), 442.0f ) );
    const std::size_t hiddenEnd = bricks.size();
    // Exposed RED below the shield, with one neighbour.
    const int exposedIdx = static_cast<int>( bricks.size() );
    bricks.push_back( brick( 560.0f, 220.0f, BrickMechanics::kTypeRed ) );
    bricks.push_back( brick( 620.0f, 220.0f ) );

    const BallState ball { { 380.0f, 160.0f }, 8.0f, { 0.0f, -260.0f } };
    const TacticalDecision d = plan( ball, kPaddle, bricks, {}, cfg, RuntimeContext {} );
    ASSERT_GE( d.bestShot.firstBrickIdx, 0 );
    const std::size_t first = static_cast<std::size_t>( d.bestShot.firstBrickIdx );
    EXPECT_FALSE( first >= hiddenBegin && first < hiddenEnd );
    EXPECT_EQ( d.bestShot.firstBrickIdx, exposedIdx );
    EXPECT_GT( d.chosenU, 0.0f );
}

TEST( RobotTacticsTest, MagLockTranslationSweepAimsAtCluster )
{
    const ArenaConfig cfg = makeCfg();
    std::vector<BrickItem> bricks;
    bricks.push_back( brick( 490.0f, 420.0f, BrickMechanics::kTypeRed ) );
    bricks.push_back( brick( 430.0f, 420.0f ) );
    bricks.push_back( brick( 550.0f, 420.0f ) );
    bricks.push_back( brick( 490.0f, 442.0f ) );
    bricks.push_back( brick( 60.0f, 560.0f ) );

    const float magOffsetX = 50.0f;
    const BallState locked { { kPaddle.x + magOffsetX, kPaddle.top() + 8.0f }, 8.0f, { 0.0f, 0.0f } };
    const Vec2 launch { 0.0f, 400.0f };
    const RuntimeContext ctx {};
    const TacticalDecision d = RobotTactics::computeMagLockAimTarget(
        locked, launch, magOffsetX, AiProtocols::kRobotMagHoldSec, kPaddle, bricks.data(), bricks.size(), cfg, ctx );
    EXPECT_EQ( d.mode, DecisionMode::AimMagLocked );
    // The vertical launch lines up with the RED cell (ball X ~ 520) within the reachable window.
    const float ballX = d.targetCenterX - 0.5f * kPaddle.w + magOffsetX;
    EXPECT_NEAR( ballX, 520.0f, 38.0f );
    EXPECT_GE( d.bestShot.blastKills, 3 );
    EXPECT_FALSE( d.magAligned );
    const float reach = cfg.paddleMaxSpeed * AiProtocols::kRobotMagHoldSec;
    EXPECT_LE( std::fabs( d.targetCenterX - kPaddle.center().x ), reach + 1e-3f );

    // No time left: the paddle stays where it is.
    const TacticalDecision none = RobotTactics::computeMagLockAimTarget(
        locked, launch, magOffsetX, 0.0f, kPaddle, bricks.data(), bricks.size(), cfg, ctx );
    EXPECT_NEAR( none.targetCenterX, kPaddle.center().x, 1e-3f );
    EXPECT_TRUE( none.magAligned );

    // Narrow arena (paddle.w >= cfg.width): no clamp UB, finite target.
    ArenaConfig narrow = cfg;
    narrow.width = 80.0f;
    const TacticalDecision n = RobotTactics::computeMagLockAimTarget(
        locked, launch, magOffsetX, AiProtocols::kRobotMagHoldSec, kPaddle, bricks.data(), bricks.size(), narrow, ctx );
    EXPECT_TRUE( std::isfinite( n.targetCenterX ) );
    const TacticalDecision t = RobotTactics::computeTacticalTarget(
        BallState { { 40.0f, 200.0f }, 8.0f, { 0.0f, -200.0f } }, kPaddle, bricks.data(), bricks.size(), nullptr, 0u, narrow, ctx );
    EXPECT_TRUE( std::isfinite( t.targetCenterX ) );
}

TEST( RobotTacticsTest, DryBounceAntiLoopOverridesBioHints )
{
    const ArenaConfig cfg = makeCfg();
    const BioCurator::CuratorAdvice hot = activeAdvice(
        BioCurator::ProtocolBias::Escalate, BioCurator::RobotTacticHint::SkillShot, BioCurator::ModulatorHint::Dopamine, 1.0f );
    for ( const unsigned int dry : { 2u, 3u, 7u } )
    {
        const RobotTactics::Profile p = RobotTactics::mapCuratorAdvice( hot, false, dry );
        EXPECT_FALSE( p.bioModulated );
        EXPECT_FLOAT_EQ( p.weights.skillShotWeight, RobotTactics::TacticalWeights {}.skillShotWeight );
        EXPECT_FLOAT_EQ( p.weights.riskyCapsuleAppetite, RobotTactics::TacticalWeights {}.riskyCapsuleAppetite );
    }
    EXPECT_TRUE( RobotTactics::mapCuratorAdvice( hot, false, 1u ).bioModulated );

    // Vertical stalemate (no brick above the drop point): bank / angled shot with |u| >= 0.32.
    std::vector<BrickItem> bricks { brick( 60.0f, 450.0f, BrickMechanics::kTypeAqua, 1u, 50.0f, 20.0f ) };
    const BallState ball { { 400.0f, 200.0f }, 8.0f, { 0.0f, -260.0f } };
    for ( const unsigned int dry : { 2u, 3u, 4u, 5u } )
    {
        RuntimeContext ctx {};
        ctx.dryBounces = dry;
        ctx.profile = RobotTactics::mapCuratorAdvice( hot, false, dry );
        const TacticalDecision d = plan( ball, kPaddle, bricks, {}, cfg, ctx );
        EXPECT_GT( std::fabs( d.targetCenterX - 400.0f ), 8.0f );
        EXPECT_GE( std::fabs( d.chosenU ), 0.32f - 1e-3f );
    }

    // Deterministic: the same state always yields the same decision (no PRNG).
    RuntimeContext c2 {};
    c2.dryBounces = 3u;
    const TacticalDecision a = plan( ball, kPaddle, bricks, {}, cfg, c2 );
    const TacticalDecision b = plan( ball, kPaddle, bricks, {}, cfg, c2 );
    EXPECT_EQ( a.targetCenterX, b.targetCenterX );
    EXPECT_EQ( a.chosenU, b.chosenU );

    // One dry bounce already penalizes near-vertical shots (|u| < 0.15).
    RuntimeContext c1 {};
    c1.dryBounces = 1u;
    const TacticalDecision one = plan( ball, kPaddle, bricks, {}, cfg, c1 );
    EXPECT_GE( std::fabs( one.chosenU ), 0.15f - 1e-3f );
}

TEST( RobotTacticsTest, BioAiWeightModulationAndSafetyInvariants )
{
    using BioCurator::ModulatorHint;
    using BioCurator::ProtocolBias;
    using BioCurator::RobotTacticHint;
    const RobotTactics::TacticalWeights def {};

    // Inactive advice: exact nominal defaults, whatever the hint fields say.
    BioCurator::CuratorAdvice off = activeAdvice( ProtocolBias::Escalate, RobotTacticHint::RedPriority, ModulatorHint::Dopamine, 1.0f );
    off.active = false;
    for ( const bool overheat : { false, true } )
    {
        const RobotTactics::Profile p = RobotTactics::mapCuratorAdvice( off, overheat, 0u );
        EXPECT_FALSE( p.bioModulated );
        EXPECT_FLOAT_EQ( p.weights.chainBlastWeight, 1.35f );
        EXPECT_FLOAT_EQ( p.weights.tunnelWeight, 1.15f );
        EXPECT_FLOAT_EQ( p.weights.armorFinishWeight, 1.10f );
        EXPECT_FLOAT_EQ( p.weights.skillShotWeight, 0.35f );
        EXPECT_FLOAT_EQ( p.weights.capsuleChaseWeight, 1.00f );
        EXPECT_FLOAT_EQ( p.weights.riskyCapsuleAppetite, 0.15f );
        EXPECT_FLOAT_EQ( p.weights.safetyMarginSec, 0.14f );
    }

    // Overheat survival profile.
    const RobotTactics::Profile hot = RobotTactics::mapCuratorAdvice(
        activeAdvice( ProtocolBias::Escalate, RobotTacticHint::SkillShot ), true, 0u );
    EXPECT_FALSE( hot.bioModulated );
    EXPECT_FLOAT_EQ( hot.weights.safetyMarginSec, 0.28f );
    EXPECT_FLOAT_EQ( hot.weights.capsuleChaseWeight, 0.35f );
    EXPECT_FLOAT_EQ( hot.weights.riskyCapsuleAppetite, -0.80f );
    EXPECT_FLOAT_EQ( hot.weights.skillShotWeight, 0.0f );

    const float pressures[] = { -5.0f, -1.0f, -0.3f, 0.0f, 0.4f, 1.0f, 9.0f,
                                std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                                -std::numeric_limits<float>::infinity() };
    for ( const auto bias : { ProtocolBias::Stabilize, ProtocolBias::Neutral, ProtocolBias::Escalate } )
    {
        for ( const auto tactic : { RobotTacticHint::Hold, RobotTacticHint::SkillShot, RobotTacticHint::RedPriority } )
        {
            for ( const auto mod : { ModulatorHint::None, ModulatorHint::Dopamine, ModulatorHint::Serotonin,
                                     ModulatorHint::Noradrenaline, ModulatorHint::Endocannabinoid } )
            {
                for ( const float pr : pressures )
                {
                    for ( const unsigned int dry : { 0u, 1u } )
                    {
                        const RobotTactics::Profile p = RobotTactics::mapCuratorAdvice( activeAdvice( bias, tactic, mod, pr ), false, dry );
                        const auto& w = p.weights;
                        EXPECT_TRUE( p.bioModulated );
                        for ( const float v : { w.chainBlastWeight, w.tunnelWeight, w.armorFinishWeight, w.skillShotWeight,
                                                w.capsuleChaseWeight, w.riskyCapsuleAppetite, w.safetyMarginSec } )
                            EXPECT_TRUE( std::isfinite( v ) );
                        EXPECT_GE( w.chainBlastWeight, 0.60f );
                        EXPECT_LE( w.chainBlastWeight, 2.40f );
                        EXPECT_GE( w.tunnelWeight, 0.50f );
                        EXPECT_LE( w.tunnelWeight, 1.80f );
                        EXPECT_GE( w.armorFinishWeight, 0.50f );
                        EXPECT_LE( w.armorFinishWeight, 1.70f );
                        EXPECT_GE( w.skillShotWeight, 0.0f );
                        EXPECT_LE( w.skillShotWeight, 0.90f );
                        EXPECT_GE( w.capsuleChaseWeight, 0.25f );
                        EXPECT_LE( w.capsuleChaseWeight, 1.60f );
                        EXPECT_GE( w.riskyCapsuleAppetite, -1.0f );
                        EXPECT_LE( w.riskyCapsuleAppetite, 1.0f );
                        EXPECT_GE( w.safetyMarginSec, 0.09f );
                        EXPECT_LE( w.safetyMarginSec, 0.30f );
                        EXPECT_GT( w.safetyMarginSec, 0.08f ); // strictly beyond the emergency window
                    }
                }
            }
        }
    }

    // Playstyle shift: Dopamine / Escalate / RedPriority vs Serotonin / Stabilize / Hold.
    const RobotTactics::Profile bold = RobotTactics::mapCuratorAdvice(
        activeAdvice( ProtocolBias::Escalate, RobotTacticHint::RedPriority, ModulatorHint::Dopamine, 0.5f ), false, 0u );
    const RobotTactics::Profile calm = RobotTactics::mapCuratorAdvice(
        activeAdvice( ProtocolBias::Stabilize, RobotTacticHint::Hold, ModulatorHint::Serotonin, -0.5f ), false, 0u );
    EXPECT_GT( bold.weights.riskyCapsuleAppetite, 0.0f );
    EXPECT_LT( calm.weights.riskyCapsuleAppetite, 0.0f );
    EXPECT_GT( bold.weights.chainBlastWeight, def.chainBlastWeight );
    EXPECT_GT( calm.weights.safetyMarginSec, bold.weights.safetyMarginSec );
    EXPECT_GT( calm.weights.tunnelWeight, def.tunnelWeight );
    EXPECT_GT( bold.weights.skillShotWeight, calm.weights.skillShotWeight );
}

TEST( RobotTacticsTest, EndToEndRobotClearsTacticalLevelWithCapsulesAndReds )
{
    const ArenaConfig cfg = makeCfg();
    std::vector<BrickItem> bricks;
    for ( int r = 0; r < 3; ++r )
    {
        for ( int c = 0; c < 6; ++c )
        {
            unsigned char type = BrickMechanics::kTypeAqua;
            if ( ( r == 0 && c == 1 ) || ( r == 1 && c == 4 ) )
                type = BrickMechanics::kTypeRed;
            else if ( r == 2 && c == 2 )
                type = BrickMechanics::kTypeBlue;
            bricks.push_back( brick( 110.0f + 84.0f * static_cast<float>( c ), 380.0f + 22.0f * static_cast<float>( r ),
                                     type, BrickMechanics::initialHpForType( type ), 80.0f, 20.0f ) );
        }
    }

    struct SimBall
    {
        BallState state {};
        bool magLocked { false };
        Vec2 magLaunchVel { 0.0f, 0.0f };
        float magOffsetX { 0.0f };
        float holdSec { 0.0f };
    };
    std::vector<SimBall> balls( 1u );
    balls[ 0 ].state = BallState { { 400.0f, 120.0f }, 8.0f, { 0.0f, -240.0f } };

    PaddleState ps { kPaddle, 0.0f };
    AiProtocols::ActiveState protocols {};
    std::vector<AiProtocols::ProtocolCapsule> capsules;
    unsigned int dryBounces = 0u;
    unsigned int kills = 0u;
    unsigned int capsulesCaught = 0u;
    bool redBlastTriggered = false;
    bool ballLost = false;
    bool spawnedSplit = false;
    bool spawnedMag = false;

    auto releaseAll = [ & ]()
    {
        for ( auto& b : balls )
        {
            if ( !b.magLocked )
                continue;
            b.magLocked = false;
            b.holdSec = 0.0f;
            const float spd = std::clamp( length( b.magLaunchVel ), cfg.minSpeed, cfg.maxSpeed );
            b.state.vel = detail::enforceMinVerticalSlope( normalizeSafe( b.magLaunchVel, { 0.35f, 0.93f } ) * spd, cfg.minAbsSinAngle );
            if ( b.state.vel.y < 0.0f )
                b.state.vel.y = -b.state.vel.y;
        }
    };

    auto onKill = [ & ]( const Aabb& box )
    {
        ++kills;
        AiProtocols::ProtocolKind kind = AiProtocols::ProtocolKind::None;
        if ( kills == 2u && !spawnedSplit )
        {
            kind = AiProtocols::ProtocolKind::Split;
            spawnedSplit = true;
        }
        else if ( kills == 6u && !spawnedMag )
        {
            kind = AiProtocols::ProtocolKind::MagLock;
            spawnedMag = true;
        }
        if ( kind == AiProtocols::ProtocolKind::None )
            return;
        AiProtocols::ProtocolCapsule cap {};
        cap.kind = kind;
        cap.box = { box.x + 0.5f * ( box.w - AiProtocols::kCapsuleWidth ), box.y, AiProtocols::kCapsuleWidth, AiProtocols::kCapsuleHeight };
        capsules.push_back( cap );
    };

    int tick = 0;
    for ( ; tick < 25000; ++tick )
    {
        std::vector<BallState> states;
        for ( const auto& b : balls )
            states.push_back( b.state );
        const std::size_t primaryIdx = AiProtocols::selectPrimaryBallIndex( states, ps.box.top() );

        std::vector<CapsuleView> views;
        for ( const auto& c : capsules )
        {
            CapsuleView v {};
            v.x = c.box.center().x;
            v.y = c.box.bottom();
            v.w = c.box.w;
            v.h = c.box.h;
            v.vy = c.fallSpeed;
            v.kind = c.kind;
            views.push_back( v );
        }

        ArenaConfig paddleCfg = cfg;
        paddleCfg.paddleMaxSpeed *= protocols.paddleSpeedScale();
        RuntimeContext ctx {};
        ctx.dryBounces = dryBounces;
        ctx.allowEmergencyCatch = !protocols.isOverheatActive();
        ctx.pierceActive = protocols.isPierceActive();
        ctx.activeBallCount = balls.size();

        const SimBall& primary = balls[ primaryIdx ];
        const TacticalDecision d = primary.magLocked
            ? RobotTactics::computeMagLockAimTarget( primary.state, primary.magLaunchVel, primary.magOffsetX,
                                                     AiProtocols::kRobotMagHoldSec - primary.holdSec, ps.box,
                                                     bricks.data(), bricks.size(), paddleCfg, ctx )
            : RobotTactics::computeTacticalTarget( primary.state, ps.box, bricks.data(), bricks.size(),
                                                   views.data(), views.size(), paddleCfg, ctx );
        const float prevX = ps.box.x;
        RobotTactics::updateTacticalRobotPaddle( ps, primary.state, d, kDt, paddleCfg, ctx.allowEmergencyCatch );
        const float paddleDx = ps.box.x - prevX;

        const AiProtocols::StepOutcome po = protocols.step( kDt );
        if ( po.magLockExpired )
            releaseAll();
        for ( const auto kind : AiProtocols::stepCapsules( capsules, ps.box, kDt ) )
        {
            ++capsulesCaught;
            protocols.activate( kind );
            if ( kind == AiProtocols::ProtocolKind::Split )
            {
                for ( const auto& clone : AiProtocols::createSplitBalls( balls[ 0 ].state, balls.size(), cfg ) )
                {
                    SimBall sb {};
                    sb.state = clone;
                    balls.push_back( sb );
                }
            }
        }

        std::vector<bool> lost( balls.size(), false );
        for ( std::size_t i = 0u; i < balls.size(); ++i )
        {
            SimBall& b = balls[ i ];
            if ( b.magLocked )
            {
                b.state.center.x = std::clamp( ps.box.x + b.magOffsetX, 8.0f, cfg.width - 8.0f );
                b.state.center.y = ps.box.top() + 8.0f + 1e-3f;
                b.holdSec += kDt;
                if ( b.holdSec >= AiProtocols::kRobotMagHoldSec )
                    releaseAll();
                continue;
            }
            const StepEvents ev = stepBall( b.state, ps.box, bricks, kDt, cfg, paddleDx, std::numeric_limits<float>::quiet_NaN(),
                                            protocols.isPierceActive() );
            if ( ev.hitPaddle )
                ++dryBounces;
            if ( ev.hitPaddleTop && protocols.isMagLockActive() && protocols.consumeMagLockCharge() )
            {
                b.magLocked = true;
                b.holdSec = 0.0f;
                b.magLaunchVel = b.state.vel;
                b.state.vel = { 0.0f, 0.0f };
                b.magOffsetX = std::clamp( b.state.center.x - ps.box.x, 8.0f, ps.box.w - 8.0f );
            }
            if ( !ev.hitBricks.empty() )
            {
                dryBounces = 0u;
                std::vector<std::size_t> reds;
                for ( const std::size_t idx : ev.hitBricks )
                {
                    if ( idx >= bricks.size() || bricks[ idx ].alive )
                        continue; // armor chipped only
                    onKill( bricks[ idx ].box );
                    if ( BrickMechanics::roleForType( bricks[ idx ].typeVal ) == BrickMechanics::BrickRole::ReactiveCell )
                        reds.push_back( idx );
                }
                if ( !reds.empty() )
                {
                    std::vector<BrickMechanics::BlastBrick> grid;
                    for ( const auto& br : bricks )
                    {
                        grid.push_back( BrickMechanics::BlastBrick {
                            { br.box.x + 0.5f * br.box.w, br.box.y + 0.5f * br.box.h }, { br.box.w, br.box.h },
                            br.typeVal, br.hp, br.alive } );
                    }
                    const BrickMechanics::BlastResult blast = BrickMechanics::resolveBlastChain( grid, reds );
                    for ( std::size_t j = 0u; j < bricks.size(); ++j )
                    {
                        if ( bricks[ j ].alive && !grid[ j ].alive )
                            onKill( bricks[ j ].box );
                        bricks[ j ].hp = grid[ j ].hp;
                        bricks[ j ].alive = grid[ j ].alive;
                    }
                    if ( !blast.destroyedIndices.empty() || !blast.survivedDamaged.empty() )
                        redBlastTriggered = true;
                }
            }
            if ( ev.ballLost )
                lost[ i ] = true;
        }
        for ( std::size_t i = balls.size(); i > 0u; --i )
        {
            if ( lost[ i - 1u ] )
                balls.erase( balls.begin() + static_cast<std::ptrdiff_t>( i - 1u ) );
        }
        if ( balls.empty() )
        {
            ballLost = true;
            break;
        }
        if ( std::none_of( bricks.begin(), bricks.end(), []( const BrickItem& b ) { return b.alive; } ) )
            break;
    }

    const int remaining = static_cast<int>( std::count_if( bricks.begin(), bricks.end(), []( const BrickItem& b ) { return b.alive; } ) );
    EXPECT_FALSE( ballLost );
    EXPECT_EQ( remaining, 0 );
    EXPECT_GE( capsulesCaught, 1u );
    EXPECT_TRUE( redBlastTriggered );
    EXPECT_LT( tick, 25000 );
}

namespace
{
    // Single-ball robot loop (no capsules). Returns the tick at which every brick is gone, or -1.
    int runRobotUntilCleared( std::vector<BrickItem>& bricks, BallState ball, const ArenaConfig& cfg, int maxTicks,
                              unsigned int& maxDry, bool& lost )
    {
        PaddleState ps { kPaddle, 0.0f };
        unsigned int dry = 0u;
        maxDry = 0u;
        lost = false;
        for ( int tick = 0; tick < maxTicks; ++tick )
        {
            RuntimeContext ctx {};
            ctx.dryBounces = dry;
            const TacticalDecision d = RobotTactics::computeTacticalTarget(
                ball, ps.box, bricks.data(), bricks.size(), nullptr, 0u, cfg, ctx );
            const float prevX = ps.box.x;
            RobotTactics::updateTacticalRobotPaddle( ps, ball, d, kDt, cfg, true );
            const StepEvents ev = stepBall( ball, ps.box, bricks, kDt, cfg, ps.box.x - prevX );
            if ( ev.hitPaddle )
                maxDry = ( std::max )( maxDry, ++dry );
            if ( !ev.hitBricks.empty() )
                dry = 0u;
            if ( ev.ballLost )
            {
                lost = true;
                return -1;
            }
            if ( std::none_of( bricks.begin(), bricks.end(), []( const BrickItem& b ) { return b.alive; } ) )
                return tick;
        }
        return -1;
    }
} // namespace

TEST( RobotTacticsTest, DryBounceEscapeReachesLoneCornerBrick )
{
    // A lone brick in a ceiling corner used to trap the robot in an endless rally: empty roof
    // shots outscored it, and corner grazes predicted by the square Minkowski box kept missing.
    // Every start must clear it (the previous planner looped for 15000 ticks on several of these).
    const ArenaConfig cfg = makeCfg();
    int runs = 0;
    for ( const float bw : { 57.0f, 80.0f } )
    {
        for ( const float bh : { 20.0f, 27.0f } )
        {
            for ( const float bx : { 0.0f, cfg.width - bw } )
            {
                for ( float sx = 40.0f; sx <= 760.0f; sx += 40.0f )
                {
                    for ( const float vx : { 0.0f, 120.0f, -150.0f } )
                    {
                        std::vector<BrickItem> bricks { brick( bx, 540.0f, BrickMechanics::kTypeAqua, 1u, bw, bh ) };
                        unsigned int maxDry = 0u;
                        bool lost = false;
                        const int tick = runRobotUntilCleared(
                            bricks, BallState { { sx, 120.0f }, 8.0f, { vx, -240.0f } }, cfg, 15000, maxDry, lost );
                        ++runs;
                        EXPECT_FALSE( lost ) << "bw " << bw << " bh " << bh << " bx " << bx << " sx " << sx << " vx " << vx;
                        EXPECT_GE( tick, 0 ) << "bw " << bw << " bh " << bh << " bx " << bx << " sx " << sx << " vx " << vx
                                             << " max dry " << maxDry;
                    }
                }
            }
        }
    }
    EXPECT_EQ( runs, 456 );
}

TEST( RobotTacticsTest, TraceRespectsRoundedBrickCorners )
{
    // Ball radius 8 against a brick at [743, 800] x [540, 560]: the ray below passes the
    // expanded AABB corner but stays 9.4 px from the real brick corner, so it is not a hit.
    const ArenaConfig cfg = makeCfg();
    std::vector<BrickItem> bricks { brick( 743.0f, 540.0f, BrickMechanics::kTypeAqua, 1u, 57.0f, 20.0f ) };
    RobotTactics::detail::BrickTable table {};
    RobotTactics::detail::buildBrickTable( bricks.data(), bricks.size(), 8.0f, cfg, table );
    const float theta = 0.4f * glm::radians( 60.0f );
    const Vec2 dir { std::sin( theta ), std::cos( theta ) };
    const auto graze = RobotTactics::detail::traceRay( { 463.6f, 39.0f }, dir, table, cfg, 8.0f, false );
    EXPECT_EQ( graze.hitCount, 0 );
    EXPECT_TRUE( graze.reachesRoof );

    // Slightly further right the reflected ray meets the rounded corner: a real hit.
    const auto hit = RobotTactics::detail::traceRay( { 480.0f, 39.0f }, dir, table, cfg, 8.0f, false );
    EXPECT_EQ( hit.hitCount, 1 );
    EXPECT_TRUE( hit.roofDownHit );

    // Face hits are unchanged: straight up into the bottom face.
    const auto face = RobotTactics::detail::traceRay( { 770.0f, 39.0f }, { 0.0f, 1.0f }, table, cfg, 8.0f, false );
    EXPECT_EQ( face.hitCount, 1 );
    EXPECT_FALSE( face.roofDownHit );
    EXPECT_NEAR( face.firstHitDist, 540.0f - 8.0f - 39.0f, 1e-3f );
}

TEST( RobotTacticsTest, PierceTraceNeverCountsABrickTwice )
{
    const ArenaConfig cfg = makeCfg();
    // A column the pierce ray passes on the way up and again on the reflected way down.
    std::vector<BrickItem> bricks { brick( 370.0f, 400.0f ), brick( 370.0f, 460.0f ) };
    RobotTactics::detail::BrickTable table {};
    RobotTactics::detail::buildBrickTable( bricks.data(), bricks.size(), 8.0f, cfg, table );
    const auto tr = RobotTactics::detail::traceRay( { 400.0f, 39.0f }, { 0.0f, 1.0f }, table, cfg, 8.0f, true );
    EXPECT_TRUE( tr.reachesRoof );
    EXPECT_EQ( tr.hitCount, 2 );
    for ( int i = 0; i < tr.hitCount; ++i )
        for ( int j = 0; j < i; ++j )
            EXPECT_NE( tr.hits[ static_cast<std::size_t>( i ) ], tr.hits[ static_cast<std::size_t>( j ) ] );

    // Bank shot through a side wall and back: still each brick once.
    std::vector<BrickItem> wallSide { brick( 700.0f, 300.0f, BrickMechanics::kTypeRed ), brick( 640.0f, 300.0f ) };
    RobotTactics::detail::buildBrickTable( wallSide.data(), wallSide.size(), 8.0f, cfg, table );
    const auto bank = RobotTactics::detail::traceRay( { 600.0f, 39.0f }, Vec2 { 0.8f, 0.6f }, table, cfg, 8.0f, true );
    for ( int i = 0; i < bank.hitCount; ++i )
        for ( int j = 0; j < i; ++j )
            EXPECT_NE( bank.hits[ static_cast<std::size_t>( i ) ], bank.hits[ static_cast<std::size_t>( j ) ] );

    // Scoring: a pierce shot through one RED is worth no more than the RED counted once.
    std::vector<BrickItem> one { brick( 370.0f, 420.0f, BrickMechanics::kTypeRed ) };
    RuntimeContext pierce {};
    pierce.pierceActive = true;
    const BallState ball { { 400.0f, 300.0f }, 8.0f, { 0.0f, -260.0f } };
    const TacticalDecision d = plan( ball, kPaddle, one, {}, cfg, pierce );
    EXPECT_LT( d.bestShot.score, 110.0f + 220.0f * 1.15f + 85.0f * 1.15f + 55.0f + 1.0f );
}
