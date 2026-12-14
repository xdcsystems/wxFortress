#pragma once

// Pure input policy for the chamber handle (mouse) lock and Left Mouse Button actions.
// Header-only, C++17, zero wx / Win32 dependencies: unit-tested headless in ut_BallPhysics.

#include <algorithm>
#include <cmath>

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

    // Half-open pixel rect [left, right) x [top, bottom), matching Win32 RECT / ::ClipCursor.
    struct PixelRect
    {
        int left = 0;
        int top = 0;
        int right = 0;  // exclusive
        int bottom = 0; // exclusive

        constexpr bool isValid() const noexcept { return right > left && bottom > top; }
    };

    struct PaddleRailInput
    {
        PixelRect screenClient {};  // full client rect in physical screen pixels
        PixelRect visibleClient {}; // screenClient intersected with the monitor rect
        float arenaWidth = 0.0f;    // logical arena width (bottom-up OpenGL space)
        float arenaHeight = 0.0f;   // logical arena height (bottom-up OpenGL space)
        float paddleX = 0.0f;       // authoritative paddle left X (arena space)
        float paddleY = 0.0f;       // authoritative paddle bottom Y (arena space, not the recoil Y)
        float paddleWidth = 0.0f;
        float paddleHeight = 0.0f;
    };

    struct PaddleRailResult
    {
        PixelRect clipRect {}; // half-open rect for ::ClipCursor
        int snapX = 0;         // initial cursor X (screen px) at the paddle center, inside clipRect
        int snapY = 0;         // initial cursor Y (screen px) == clipRect.top
        bool valid = false;
    };

    namespace detail
    {
        inline bool isFinitePositive( float v ) noexcept
        {
            return std::isfinite( v ) && v > 0.0f;
        }

        inline double clampD( double v, double lo, double hi ) noexcept
        {
            return ( std::min )( ( std::max )( v, lo ), hi );
        }

        inline int clampI( int v, int lo, int hi ) noexcept
        {
            return ( std::min )( ( std::max )( v, lo ), hi );
        }
    } // namespace detail

    // 1 px tall cursor rail on the paddle vertical center, inset by half the paddle width on both
    // sides, so the handle X maps 1:1 onto the paddle center with no dead zone at the walls.
    // All outputs are physical screen pixels; the scale comes from the physical client rect, so a
    // DPI-scaled window never mixes logical and physical sizes.
    inline PaddleRailResult computePaddleCenterRail( const PaddleRailInput& in ) noexcept
    {
        PaddleRailResult out {};
        if ( !in.screenClient.isValid() || !in.visibleClient.isValid() )
            return out;
        // Checked on the visible rect before it collapses to a 1 px rail.
        if ( ( in.visibleClient.right - in.visibleClient.left ) < kMinLockExtentPx ||
             ( in.visibleClient.bottom - in.visibleClient.top ) < kMinLockExtentPx )
            return out;
        if ( !detail::isFinitePositive( in.arenaWidth ) || !detail::isFinitePositive( in.arenaHeight ) ||
             !detail::isFinitePositive( in.paddleWidth ) || !detail::isFinitePositive( in.paddleHeight ) ||
             !std::isfinite( in.paddleX ) || !std::isfinite( in.paddleY ) )
            return out;

        const int clientW = in.screenClient.right - in.screenClient.left;
        const int clientH = in.screenClient.bottom - in.screenClient.top;
        const double scaleX = static_cast<double>( clientW ) / static_cast<double>( in.arenaWidth );
        const double scaleY = static_cast<double>( clientH ) / static_cast<double>( in.arenaHeight );

        // Vertical pin: paddle center, bottom-up arena Y inverted to top-down client Y.
        const double centerYArena = static_cast<double>( in.paddleY ) + 0.5 * static_cast<double>( in.paddleHeight );
        const double clientYf = ( static_cast<double>( in.arenaHeight ) - centerYArena ) * scaleY;
        const int clientY = static_cast<int>(
            std::lround( detail::clampD( clientYf, 0.0, static_cast<double>( clientH - 1 ) ) ) );
        const int yPin = detail::clampI(
            in.screenClient.top + clientY, in.visibleClient.top, in.visibleClient.bottom - 1 );

        // Horizontal rail: paddle center range [halfW, arenaWidth - halfW].
        const double halfW = 0.5 * static_cast<double>( in.paddleWidth );
        const double maxClientX = static_cast<double>( clientW - 1 );
        int xMin = static_cast<int>( detail::clampD( std::ceil( halfW * scaleX ), 0.0, maxClientX ) );
        int xMax = static_cast<int>( detail::clampD(
            std::floor( ( static_cast<double>( in.arenaWidth ) - halfW ) * scaleX ), 0.0, maxClientX ) );
        if ( xMin > xMax )
        {
            // Window narrower than the paddle: a single centered column.
            xMin = clientW / 2;
            xMax = xMin;
        }

        PixelRect rail {};
        rail.left = in.screenClient.left + xMin;
        rail.right = in.screenClient.left + xMax + 1; // half-open: xMax itself stays reachable
        rail.top = yPin;
        rail.bottom = yPin + 1;

        // Multi-monitor / partially off-screen safety.
        PixelRect clip {};
        clip.left = ( std::max )( rail.left, in.visibleClient.left );
        clip.right = ( std::min )( rail.right, in.visibleClient.right );
        clip.top = ( std::max )( rail.top, in.visibleClient.top );
        clip.bottom = ( std::min )( rail.bottom, in.visibleClient.bottom );
        if ( !clip.isValid() )
            return out;

        const double centerXArena = static_cast<double>( in.paddleX ) + 0.5 * static_cast<double>( in.paddleWidth );
        const double snapClientX = detail::clampD( centerXArena * scaleX, 0.0, maxClientX );
        const int rawSnapX = in.screenClient.left + static_cast<int>( std::lround( snapClientX ) );

        out.clipRect = clip;
        out.snapX = detail::clampI( rawSnapX, clip.left, clip.right - 1 );
        out.snapY = clip.top;
        out.valid = true;
        return out;
    }
} // namespace InputPolicy
