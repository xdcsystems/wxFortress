#include <array>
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
