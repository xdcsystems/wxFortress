#include <array>
#include <limits>
#include <gtest/gtest.h>

#include "InputPolicy.hpp"

namespace
{
    using InputPolicy::GamePhase;
    using InputPolicy::LeftClickAction;
    using InputPolicy::LockContext;
    using InputPolicy::LockDecision;

    constexpr std::array<GamePhase, 8> kAllPhases {{
        GamePhase::Play,
        GamePhase::NewRound,
        GamePhase::Launching,
        GamePhase::Countdown,
        GamePhase::Run,
        GamePhase::Pause,
        GamePhase::Help,
        GamePhase::Finished
    }};

    // Fully eligible context: active operator play in an 800x729 chamber.
    LockContext eligibleContext()
    {
        LockContext ctx {};
        ctx.phase = GamePhase::Run;
        ctx.isInitialized = true;
        ctx.isRunning = true;
        ctx.isRobotMode = false;
        ctx.isTestingBuild = false;
        ctx.hostActive = true;
        ctx.windowVisible = true;
        ctx.windowIconized = false;
        ctx.clientWidth = 800;
        ctx.clientHeight = 729;
        return ctx;
    }

    void expectNoLock( const LockContext& ctx )
    {
        for ( const bool inside : { false, true } )
        {
            for ( const bool locked : { false, true } )
            {
                const LockDecision d = InputPolicy::shouldLockMouse( ctx, inside, locked );
                EXPECT_FALSE( d.shouldLock );
                EXPECT_FALSE( d.shouldArm );
            }
        }
    }
} // namespace

TEST( InputPolicyTest, LockOnlyInRunPhase )
{
    for ( const GamePhase phase : kAllPhases )
    {
        LockContext ctx = eligibleContext();
        ctx.phase = phase;
        const LockDecision d = InputPolicy::shouldLockMouse( ctx, true, false );
        EXPECT_EQ( d.shouldLock, phase == GamePhase::Run ) << static_cast<int>( phase );
        EXPECT_FALSE( d.shouldArm ) << static_cast<int>( phase );
        if ( phase != GamePhase::Run )
            expectNoLock( ctx );
    }
}

TEST( InputPolicyTest, LockReleasedForRobotTestingAndInactiveHost )
{
    LockContext ctx = eligibleContext();
    ctx.isRobotMode = true;
    expectNoLock( ctx );

    ctx = eligibleContext();
    ctx.isTestingBuild = true;
    expectNoLock( ctx );

    ctx = eligibleContext();
    ctx.hostActive = false;
    expectNoLock( ctx );

    ctx = eligibleContext();
    ctx.windowIconized = true;
    expectNoLock( ctx );

    ctx = eligibleContext();
    ctx.windowVisible = false;
    expectNoLock( ctx );

    ctx = eligibleContext();
    ctx.isInitialized = false;
    expectNoLock( ctx );

    ctx = eligibleContext();
    ctx.isRunning = false;
    expectNoLock( ctx );
}

TEST( InputPolicyTest, DegenerateClientRectNeverLocks )
{
    LockContext ctx = eligibleContext();
    ctx.clientWidth = 15;
    expectNoLock( ctx );

    ctx = eligibleContext();
    ctx.clientHeight = 15;
    expectNoLock( ctx );

    ctx = eligibleContext();
    ctx.clientWidth = 0;
    ctx.clientHeight = 0;
    expectNoLock( ctx );

    ctx = eligibleContext();
    ctx.clientWidth = -800;
    expectNoLock( ctx );

    // Exact 16x16 boundary is eligible.
    ctx = eligibleContext();
    ctx.clientWidth = 16;
    ctx.clientHeight = 16;
    EXPECT_TRUE( InputPolicy::shouldLockMouse( ctx, true, false ).shouldLock );
}

TEST( InputPolicyTest, ArmedOnEnterThenLocks )
{
    const LockContext ctx = eligibleContext();

    // LAUNCH clicked on the control panel (x = 904): cursor outside the chamber -> arm only.
    LockDecision d = InputPolicy::shouldLockMouse( ctx, false, false );
    EXPECT_FALSE( d.shouldLock );
    EXPECT_TRUE( d.shouldArm );

    // Cursor re-enters the 800x729 chamber -> lock.
    d = InputPolicy::shouldLockMouse( ctx, true, false );
    EXPECT_TRUE( d.shouldLock );
    EXPECT_FALSE( d.shouldArm );

    // Already locked stays locked even if the reported cursor position is outside.
    d = InputPolicy::shouldLockMouse( ctx, false, true );
    EXPECT_TRUE( d.shouldLock );
    EXPECT_FALSE( d.shouldArm );
}

TEST( InputPolicyTest, AutoPauseOnDeactivation )
{
    EXPECT_TRUE( InputPolicy::shouldAutoPauseOnDeactivation( GamePhase::Run, true, false, false ) );
    EXPECT_FALSE( InputPolicy::shouldAutoPauseOnDeactivation( GamePhase::Run, true, false, true ) );
    EXPECT_FALSE( InputPolicy::shouldAutoPauseOnDeactivation( GamePhase::Run, true, true, false ) );
    EXPECT_FALSE( InputPolicy::shouldAutoPauseOnDeactivation( GamePhase::Run, false, false, false ) );

    for ( const GamePhase phase : kAllPhases )
    {
        if ( phase == GamePhase::Run )
            continue;
        EXPECT_FALSE( InputPolicy::shouldAutoPauseOnDeactivation( phase, true, false, false ) ) << static_cast<int>( phase );
    }
}

TEST( InputPolicyTest, LeftClickActionPerPhase )
{
    for ( const GamePhase phase : kAllPhases )
    {
        for ( const bool magLock : { false, true } )
        {
            // Clicks outside the chamber never act.
            EXPECT_EQ( InputPolicy::resolveLeftClickAction( phase, false, magLock ), LeftClickAction::Ignore );

            LeftClickAction expected = LeftClickAction::Ignore;
            if ( phase == GamePhase::NewRound )
                expected = LeftClickAction::LaunchRound;
            if ( phase == GamePhase::Run && magLock )
                expected = LeftClickAction::ReleaseMagLock;
            if ( phase == GamePhase::Pause )
                expected = LeftClickAction::ResumeFromPause;
            EXPECT_EQ( InputPolicy::resolveLeftClickAction( phase, true, magLock ), expected )
                << static_cast<int>( phase ) << " magLock=" << magLock;
        }
    }

    // An accidental click during active play must never pause the game.
    EXPECT_EQ( InputPolicy::resolveLeftClickAction( GamePhase::Run, true, false ), LeftClickAction::Ignore );
    EXPECT_EQ( InputPolicy::resolveLeftClickAction( GamePhase::Run, true, true ), LeftClickAction::ReleaseMagLock );
}

namespace
{
    using InputPolicy::PaddleRailInput;
    using InputPolicy::PaddleRailResult;
    using InputPolicy::PixelRect;

    // 800x600 arena with the paddle centered at its rest position {362, 15, 76, 12}.
    PaddleRailInput standardRailInput()
    {
        PaddleRailInput in {};
        in.screenClient = { 0, 0, 800, 600 };
        in.visibleClient = { 0, 0, 800, 600 };
        in.arenaWidth = 800.0f;
        in.arenaHeight = 600.0f;
        in.paddleX = 362.0f;
        in.paddleY = 15.0f;
        in.paddleWidth = 76.0f;
        in.paddleHeight = 12.0f;
        return in;
    }

    void expectRect( const PixelRect& r, int left, int top, int right, int bottom )
    {
        EXPECT_EQ( r.left, left );
        EXPECT_EQ( r.top, top );
        EXPECT_EQ( r.right, right );
        EXPECT_EQ( r.bottom, bottom );
    }

    void expectInside( const PixelRect& inner, const PixelRect& outer )
    {
        EXPECT_GE( inner.left, outer.left );
        EXPECT_GE( inner.top, outer.top );
        EXPECT_LE( inner.right, outer.right );
        EXPECT_LE( inner.bottom, outer.bottom );
    }
} // namespace

TEST( InputPolicyRailTest, Standard800x600At100Percent )
{
    const PaddleRailResult r = InputPolicy::computePaddleCenterRail( standardRailInput() );
    ASSERT_TRUE( r.valid );
    // 1 px tall rail at 600 - 21 = 579; X half-open [38, 763) reaches the right wall center 762.
    expectRect( r.clipRect, 38, 579, 763, 580 );
    EXPECT_EQ( r.snapX, 400 );
    EXPECT_EQ( r.snapY, 579 );
}

TEST( InputPolicyRailTest, PaddleAtWallsSnapsInsideRail )
{
    PaddleRailInput in = standardRailInput();
    in.paddleX = 0.0f;
    PaddleRailResult r = InputPolicy::computePaddleCenterRail( in );
    ASSERT_TRUE( r.valid );
    EXPECT_EQ( r.snapX, 38 );

    in.paddleX = 800.0f - 76.0f;
    r = InputPolicy::computePaddleCenterRail( in );
    ASSERT_TRUE( r.valid );
    EXPECT_EQ( r.snapX, 762 );
    EXPECT_EQ( r.snapX, r.clipRect.right - 1 );
}

TEST( InputPolicyRailTest, Dpi150PercentScalesToPhysicalPixels )
{
    PaddleRailInput in = standardRailInput();
    in.screenClient = { 100, 50, 1300, 950 };
    in.visibleClient = in.screenClient;
    const PaddleRailResult r = InputPolicy::computePaddleCenterRail( in );
    ASSERT_TRUE( r.valid );
    // Y: 50 + lround( 579 * 1.5 ) = 919. X: [100 + ceil( 38 * 1.5 ), 100 + floor( 762 * 1.5 ) + 1).
    expectRect( r.clipRect, 157, 919, 1244, 920 );
    EXPECT_EQ( r.snapX, 100 + 600 );
    EXPECT_EQ( r.snapY, 919 );
}

TEST( InputPolicyRailTest, MultiMonitorNegativeCoordinates )
{
    PaddleRailInput in = standardRailInput();
    in.screenClient = { -1000, -200, -200, 400 };
    in.visibleClient = in.screenClient;
    PaddleRailResult r = InputPolicy::computePaddleCenterRail( in );
    ASSERT_TRUE( r.valid );
    expectRect( r.clipRect, -962, 379, -237, 380 );
    EXPECT_EQ( r.snapX, -600 );
    EXPECT_EQ( r.snapY, 379 );

    // The window's left part hangs off the monitor: the rail is cut to the visible part and the
    // snap point stays inside it.
    in.visibleClient = { -900, -200, -200, 400 };
    in.paddleX = 0.0f;
    r = InputPolicy::computePaddleCenterRail( in );
    ASSERT_TRUE( r.valid );
    expectRect( r.clipRect, -900, 379, -237, 380 );
    expectInside( r.clipRect, in.visibleClient );
    EXPECT_EQ( r.snapX, -900 );
}

TEST( InputPolicyRailTest, PaddleWiderThanWindowCollapsesToCenter )
{
    PaddleRailInput in = standardRailInput();
    in.paddleWidth = 900.0f;
    in.paddleX = -50.0f;
    const PaddleRailResult r = InputPolicy::computePaddleCenterRail( in );
    ASSERT_TRUE( r.valid );
    expectRect( r.clipRect, 400, 579, 401, 580 );
    EXPECT_EQ( r.snapX, 400 );
}

TEST( InputPolicyRailTest, TinyVisibleClientIsRejected )
{
    PaddleRailInput in = standardRailInput();
    in.visibleClient = { 0, 0, 12, 12 };
    EXPECT_FALSE( InputPolicy::computePaddleCenterRail( in ).valid );

    in.visibleClient = { 0, 0, 800, InputPolicy::kMinLockExtentPx - 1 };
    EXPECT_FALSE( InputPolicy::computePaddleCenterRail( in ).valid );

    // Exactly the minimum extent, around the paddle center: still lockable.
    in.visibleClient = { 392, 571, 392 + InputPolicy::kMinLockExtentPx, 571 + InputPolicy::kMinLockExtentPx };
    const PaddleRailResult r = InputPolicy::computePaddleCenterRail( in );
    ASSERT_TRUE( r.valid );
    expectRect( r.clipRect, 392, 579, 408, 580 );
    EXPECT_EQ( r.snapX, 400 );
}

TEST( InputPolicyRailTest, InvalidGeometryIsRejected )
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    for ( const float bad : { 0.0f, -1.0f, nan, inf } )
    {
        PaddleRailInput in = standardRailInput();
        in.arenaWidth = bad;
        EXPECT_FALSE( InputPolicy::computePaddleCenterRail( in ).valid ) << "arenaWidth " << bad;

        in = standardRailInput();
        in.arenaHeight = bad;
        EXPECT_FALSE( InputPolicy::computePaddleCenterRail( in ).valid ) << "arenaHeight " << bad;

        in = standardRailInput();
        in.paddleWidth = bad;
        EXPECT_FALSE( InputPolicy::computePaddleCenterRail( in ).valid ) << "paddleWidth " << bad;

        in = standardRailInput();
        in.paddleHeight = bad;
        EXPECT_FALSE( InputPolicy::computePaddleCenterRail( in ).valid ) << "paddleHeight " << bad;
    }

    PaddleRailInput in = standardRailInput();
    in.paddleX = nan;
    EXPECT_FALSE( InputPolicy::computePaddleCenterRail( in ).valid );

    in = standardRailInput();
    in.screenClient = { 10, 10, 10, 600 };
    EXPECT_FALSE( InputPolicy::computePaddleCenterRail( in ).valid );
}

TEST( InputPolicyRailTest, OffScreenBottomClampsInsideVisibleClient )
{
    PaddleRailInput in = standardRailInput();
    // The lower 100 px of the window (including the paddle row at 579) hang below the monitor.
    in.visibleClient = { 0, 0, 800, 500 };
    const PaddleRailResult r = InputPolicy::computePaddleCenterRail( in );
    ASSERT_TRUE( r.valid );
    expectRect( r.clipRect, 38, 499, 763, 500 );
    expectInside( r.clipRect, in.visibleClient );
    EXPECT_EQ( r.snapY, 499 );
}
