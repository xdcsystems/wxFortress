#pragma once

// Pure input policy for the chamber handle (mouse) lock and Left Mouse Button actions.
// Header-only, C++17, zero wx / Win32 dependencies: unit-tested headless in ut_BallPhysics.

namespace InputPolicy
{
    enum class GamePhase : unsigned char
    {
        Play,
        NewRound,
        Launching,
        Countdown,
        Run,
        Pause,
        Help,
        Finished
    };

    // Ignore, not None: X11 <GL/glxew.h> defines a None macro.
    enum class LeftClickAction : unsigned char
    {
        Ignore,
        LaunchRound,
        ReleaseMagLock,
        ResumeFromPause
    };

    struct LockContext
    {
        GamePhase phase = GamePhase::Play;
        bool isInitialized = false;
        bool isRunning = false;
        bool isRobotMode = false;
        bool isTestingBuild = false;
        bool hostActive = false;
        bool windowVisible = false;
        bool windowIconized = false;
        int clientWidth = 0;
        int clientHeight = 0;
    };

    struct LockDecision
    {
        bool shouldLock = false;
        bool shouldArm = false;
    };

    // Smallest client rect (px) the handle may be locked to.
    inline constexpr int kMinLockExtentPx = 16;

    // The handle is locked only during active, operator-controlled play of a visible, focused host.
    inline constexpr bool isLockEligible( const LockContext& ctx ) noexcept
    {
        return !ctx.isTestingBuild &&
            ctx.isInitialized &&
            ctx.isRunning &&
            ctx.phase == GamePhase::Run &&
            !ctx.isRobotMode &&
            ctx.hostActive &&
            ctx.windowVisible &&
            !ctx.windowIconized &&
            ctx.clientWidth >= kMinLockExtentPx &&
            ctx.clientHeight >= kMinLockExtentPx;
    }

    // Armed-on-enter: when the cursor is outside the chamber (e.g. on the LAUNCH button of the
    // control panel), the lock waits until the cursor re-enters, so the clip never drags the
    // handle (and the paddle) to the chamber edge on the first RUN frame.
    inline constexpr LockDecision shouldLockMouse(
        const LockContext& ctx, bool cursorInsideClient, bool alreadyLocked ) noexcept
    {
        if ( !isLockEligible( ctx ) )
            return { false, false };
        if ( alreadyLocked || cursorInsideClient )
            return { true, false };
        return { false, true };
    }

    // Focus loss / deactivation pauses only active operator play (never robot mode or teardown).
    inline constexpr bool shouldAutoPauseOnDeactivation(
        GamePhase phase, bool isRunning, bool isBeingDeleted, bool isRobotMode ) noexcept
    {
        return isRunning && !isBeingDeleted && phase == GamePhase::Run && !isRobotMode;
    }

    // Classic LMB: launch a new round, release Mag-Lock, or resume from stasis. An accidental
    // click during active play (no Mag-Lock) never pauses the game.
    inline constexpr LeftClickAction resolveLeftClickAction(
        GamePhase phase, bool cursorInsideClient, bool hasMagLockedBalls ) noexcept
    {
        if ( !cursorInsideClient )
            return LeftClickAction::Ignore;

        switch ( phase )
        {
            case GamePhase::NewRound:
                return LeftClickAction::LaunchRound;
            case GamePhase::Run:
                return hasMagLockedBalls ? LeftClickAction::ReleaseMagLock : LeftClickAction::Ignore;
            case GamePhase::Pause:
                return LeftClickAction::ResumeFromPause;
            case GamePhase::Play:
            case GamePhase::Launching:
            case GamePhase::Countdown:
            case GamePhase::Help:
            case GamePhase::Finished:
                break;
        }
        return LeftClickAction::Ignore;
    }
} // namespace InputPolicy
