// For compilers that support precompilation, includes "wx/wx.h".
#include <wx/wxprec.h>

// for all others, include the necessary headers (this file is usually all you
// need because it includes almost all "standard" wxWidgets headers)
#ifndef WX_PRECOMP
    #include <wx/wx.h>
#endif

#include <algorithm>
#include <string>

#if defined( WXFORTRESS_ENABLE_BIOCORE ) && WXFORTRESS_ENABLE_BIOCORE && !defined( WXFORTRESS_TESTING )
    #include <wx/filename.h>
    #include <wx/stdpaths.h>
#endif

#if wxUSE_DISPLAY
    #include <wx/display.h>
#endif

#include <GL/glew.h>

#if defined( _WIN32 )
    #include <GL/wglew.h>
    #include <dwmapi.h>
    #include <mmsystem.h>
#endif

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "App.h"
#include "Common/defs.h"
#include "Common/Timer.h"
#include "Common/Tools.h"
#include "Renderer/ResourceManager.h"
#include "Renderer/Shader.h"
#include "Renderer/SpriteRenderer.h"
#include "Renderer/Overlay.h"
#include "Renderer/TextRenderer.h"
#include "Sounds/SoundManager.h"
#include "Shapes/AiProtocols.hpp"
#include "Shapes/ShapesManager.h"
#include "Shapes/ParticleGenerator.h"
#include "Video/MediaManager.h"

#include "RenderWindow.h"

#if defined( __linux__ ) || defined( __LINUX__ )
    // Include after project headers so X11 macros (e.g. None, Bool, Status) never pollute C++ enums.
    #include <GL/glxew.h>
#endif


DEFINE_LOCAL_EVENT_TYPE( wxEVT_WND_INITIALIZED )
DEFINE_LOCAL_EVENT_TYPE( wxEVT_LAUNCH_PRESSED )
DEFINE_LOCAL_EVENT_TYPE( wxEVT_NEW_ROUND_STARTED )
DEFINE_LOCAL_EVENT_TYPE( wxEVT_STAGE_FINISHED )
DEFINE_LOCAL_EVENT_TYPE( wxEVT_RESET )


// clang-format off
BEGIN_EVENT_TABLE( RenderWindow, wxGLCanvas )
    EVT_PAINT( RenderWindow::onPaint )
    EVT_KEY_DOWN( RenderWindow::onKeyPressed )
    EVT_KEY_UP( RenderWindow::onKeyReleased )
    EVT_KILL_FOCUS( RenderWindow::onKillFocus )
    EVT_MOTION( RenderWindow::onMouseMove )
    EVT_ENTER_WINDOW( RenderWindow::onMouseEnter )
    EVT_LEAVE_WINDOW( RenderWindow::onMouseLeave )
    EVT_LEFT_DOWN( RenderWindow::onLeftDown )
    EVT_LEFT_DCLICK( RenderWindow::onLeftDown )
    EVT_SIZE( RenderWindow::onSize )
    EVT_COMMAND( wxID_ANY, wxEVT_CURRENT_SCORE_INCREASED, RenderWindow::onScoreIncreased )
    EVT_COMMAND( wxID_ANY, wxEVT_ROUND_COMPLETED, RenderWindow::onRoundCompleted )
    EVT_COMMAND( wxID_ANY, wxEVT_BALL_LOST, RenderWindow::onBallLost )
    EVT_COMMAND( wxID_ANY, wxEVT_PING, RenderWindow::onPaddleContact )
    EVT_COMMAND( wxID_ANY, wxEVT_PONG, RenderWindow::onPaddleContact )
    EVT_COMMAND( wxID_ANY, wxEVT_ARMOR_HIT, RenderWindow::onArmorHit )
    EVT_COMMAND( wxID_ANY, wxEVT_PROTOCOL_ACTIVATED, RenderWindow::onProtocolActivated )
    EVT_COMMAND( wxID_ANY, wxEVT_TELEMETRY_SIGNAL, RenderWindow::onTelemetrySignal )
    EVT_COMMAND( wxID_ANY, wxEVT_STAGE_FINISHED, RenderWindow::onStageFinished )
    EVT_COMMAND( wxID_ANY, wxEVT_CHAR_SHOW, RenderWindow::onTextCharShow )
END_EVENT_TABLE()
// clang-format on

RenderWindow::RenderWindow(
    wxWindow *parent,
    wxWindowID id,
    const int *attribList,
    const wxSize &size,
    long style,
    const wxString &name,
    const wxPalette &palette )
    : wxGLCanvas( parent, id, attribList, { 0, 0 }, { 1, 1 }, style, name, palette )
{
    SetMinSize( size );

    m_context = std::make_unique<wxGLContext>( this );
    if ( !m_context->IsOK() )
    {
        throw std::runtime_error( "Unable to create wxGLContext" );
    }

    ResourceManager::LoadResources();

    SetBackgroundStyle( wxBG_STYLE_PAINT );
    SetExtraStyle( wxWS_EX_PROCESS_IDLE );
    wxIdleEvent::SetMode( wxIDLE_PROCESS_SPECIFIED );

#if defined( _WIN32 )
    timeBeginPeriod( 1 );
#endif

    m_timer = std::make_shared<Timer>( false );

    Bind( wxEVT_IDLE, &RenderWindow::onIdle, this );
}

RenderWindow::~RenderWindow()
{
    releaseMouseLock();
    m_bioCurator.stop();
    ensureContextCurrent();
    if ( m_mediaManager )
        m_mediaManager->reset();
    ResourceManager::Clear();
#if defined( _WIN32 )
    timeEndPeriod( 1 );
#endif
}

void RenderWindow::ensureContextCurrent()
{
    if ( !m_context )
        return;

#if defined( _WIN32 )
    if ( wglGetCurrentContext() == m_context->GetGLRC() && wglGetCurrentDC() == GetHDC() )
        return;
#elif ( defined( __linux__ ) || defined( __LINUX__ ) ) && ( !defined( wxUSE_GLCANVAS_EGL ) || !wxUSE_GLCANVAS_EGL )
    // Skip the redundant glXMakeCurrent round trip when this context is already bound. wxGLContext
    // does not expose its GLXContext on X11, so the one bound by our last SetCurrent() is remembered.
    const GLXContext current = glXGetCurrentContext();
    const GLXDrawable drawable = glXGetCurrentDrawable();
    if ( current != nullptr && drawable != 0 &&
         static_cast<const void*>( current ) == m_boundGlxContext &&
         static_cast<unsigned long>( drawable ) == m_boundGlxDrawable )
        return;
    if ( SetCurrent( *m_context ) )
    {
        cacheBoundGlxContext();
        return;
    }
    m_boundGlxContext = nullptr;
    m_boundGlxDrawable = 0;
    return;
#endif
    SetCurrent( *m_context );
}

#if ( defined( __linux__ ) || defined( __LINUX__ ) ) && ( !defined( wxUSE_GLCANVAS_EGL ) || !wxUSE_GLCANVAS_EGL )
// Remembers what our successful SetCurrent() bound, for ensureContextCurrent().
void RenderWindow::cacheBoundGlxContext()
{
    m_boundGlxContext = static_cast<const void*>( glXGetCurrentContext() );
    m_boundGlxDrawable = static_cast<unsigned long>( glXGetCurrentDrawable() );
}
#endif

// Queries the refresh period of the display hosting this window (DWM on Win32, wxDisplay elsewhere).
// Called on swap setup and after every host move, so a monitor with another refresh rate is picked up.
void RenderWindow::refreshNominalDisplayPeriod()
{
#if defined( _WIN32 )
    BOOL dwmEnabled = FALSE;
    if ( SUCCEEDED( DwmIsCompositionEnabled( &dwmEnabled ) ) && dwmEnabled == TRUE )
    {
        DWM_TIMING_INFO ti {};
        ti.cbSize = sizeof( ti );
        LARGE_INTEGER freq {};
        if ( SUCCEEDED( DwmGetCompositionTimingInfo( nullptr, &ti ) ) &&
             QueryPerformanceFrequency( &freq ) &&
             ti.qpcRefreshPeriod > 0 && freq.QuadPart > 0 )
        {
            FramePacing::setNominalPeriodSec(
                m_framePacer,
                static_cast<double>( ti.qpcRefreshPeriod ) / static_cast<double>( freq.QuadPart ) );
        }
    }
#elif wxUSE_DISPLAY
    // wxNOT_FOUND (e.g. headless Xvfb) keeps the current period instead of asserting.
    const int dispIdx = wxDisplay::GetFromWindow( this );
    if ( dispIdx != wxNOT_FOUND )
    {
        const int hz = wxDisplay( static_cast<unsigned>( dispIdx ) ).GetCurrentMode().refresh;
        if ( hz >= 24 && hz <= 360 )
            FramePacing::setNominalPeriodSec( m_framePacer, 1.0 / static_cast<double>( hz ) );
    }
#endif
}

void RenderWindow::configureSwapAndPacing()
{
    refreshNominalDisplayPeriod();

#if defined( _WIN32 )
    BOOL dwmEnabled = FALSE;
    m_useDwmPacing = SUCCEEDED( DwmIsCompositionEnabled( &dwmEnabled ) ) && dwmEnabled == TRUE;
    if ( m_useDwmPacing )
    {
        // Let DwmFlush() own VBlank pacing to avoid ATI WDDM 1.1 SwapBuffers(interval=1) stalls.
        if ( wglSwapIntervalEXT )
            wglSwapIntervalEXT( 0 );

        m_framePacer.paceExternally = true;
    }
    else if ( wglSwapIntervalEXT )
    {
        wglSwapIntervalEXT( 1 );
    }
#elif defined( __linux__ ) || defined( __LINUX__ )
    // Prefer GLX_EXT_swap_control, then MESA, then SGI (positive interval = 1).
    if ( GLXEW_EXT_swap_control && glXSwapIntervalEXT )
    {
        Display* dpy = glXGetCurrentDisplay();
        GLXDrawable drawable = glXGetCurrentDrawable();
        if ( dpy && drawable )
            glXSwapIntervalEXT( dpy, drawable, 1 );
    }
    else if ( GLXEW_MESA_swap_control && glXSwapIntervalMESA )
    {
        glXSwapIntervalMESA( 1 );
    }
    else if ( GLXEW_SGI_swap_control && glXSwapIntervalSGI )
    {
        glXSwapIntervalSGI( 1 );
    }
#endif
}

bool RenderWindow::waitForVBlank()
{
#if defined( _WIN32 )
    if ( m_useDwmPacing )
    {
        if ( SUCCEEDED( DwmFlush() ) )
            return true;

        m_useDwmPacing = false;
        if ( wglSwapIntervalEXT )
            wglSwapIntervalEXT( 1 );
        return false;
    }
    return true;
#else
    return true;
#endif
}

void RenderWindow::initializeGLEW()
{
    glewExperimental = GL_TRUE;
    GLenum err = glewInit();
    if ( err != GLEW_OK )
    {
        const GLubyte *msg = glewGetErrorString( err );
        throw std::runtime_error( reinterpret_cast<const char *>( msg ) );
    }
    // Drain any benign GL_INVALID_ENUM emitted by glewInit() on modern drivers (bounded).
    for ( int i = 0; i < 64 && glGetError() != GL_NO_ERROR; ++i ) {}
}

void RenderWindow::setupGraphics()
{
    configureSwapAndPacing();

    GL_CHECK( glClearColor( 0.0, 0.0, 0.0, 1.0 ) );
    GL_CHECK( glEnable( GL_BLEND ) );
    GL_CHECK( glDisable( GL_DEPTH_TEST ) );
    GL_CHECK( glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA ) );
}

void RenderWindow::init()
{
    m_spriteRenderer = std::make_shared<SpriteRenderer>();
    m_shapesManager = std::make_shared<Shapes::ShapesManager>( this, m_spriteRenderer );
    m_overlay = std::make_shared<Overlay>( m_spriteRenderer );

    m_soundManager->init();

    startBioCurator();
}

void RenderWindow::startBioCurator()
{
    // Unit tests (WXFORTRESS_TESTING) never spawn the worker nor touch the user's data directory.
#if defined( WXFORTRESS_ENABLE_BIOCORE ) && WXFORTRESS_ENABLE_BIOCORE && !defined( WXFORTRESS_TESTING )
    const App& app = wxGetApp();
    if ( app.isBioCoreDisabled() || m_bioCurator.isRunning() )
        return;

    wxString path = app.bioCoreBrainPath();
    if ( path.empty() )
        path = wxFileName( wxStandardPaths::Get().GetUserLocalDataDir(), "curator_brain.bion" ).GetFullPath();

    // A bare file name (no directory part) lives in the current working directory; a path without
    // a file name (trailing separator) disables persistence.
    BioCurator::BridgeConfig cfg {};
    const wxFileName target( path );
    if ( !target.GetFullName().empty() )
    {
        const wxString dir = target.GetPath();
        if ( dir.empty() || target.DirExists() || wxFileName::Mkdir( dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) )
            cfg.brainPath = std::string( path.utf8_str() );
    }
    m_bioCurator.start( cfg );
#endif
}

// ~5 Hz exchange with the Curator worker, driven by accumulated game time while running.
void RenderWindow::tickBioCurator( double dtSec )
{
    if ( !m_shapesManager || !m_bioCurator.isRunning() || !( dtSec > 0.0 ) )
        return;
    m_curatorAccumSec += dtSec;
    if ( m_curatorAccumSec < BioCurator::kTickPeriodMs / 1000.0 )
        return;
    m_curatorAccumSec = 0.0;

    publishBioCuratorSnapshot();
    m_curatorAdvice = m_bioCurator.pollAdvice();
    m_shapesManager->setCuratorAdvice( m_curatorAdvice );
}

// Wait-free hand-off of the current observation (with the record gap) to the Curator worker.
void RenderWindow::publishBioCuratorSnapshot()
{
    if ( !m_shapesManager || !m_bioCurator.isRunning() )
        return;
    BioCurator::InputSnapshot in = m_shapesManager->curatorSnapshot();
    in.recordGapNorm = ( m_hiScore > 0u && m_currentScore < m_hiScore )
        ? static_cast<double>( m_hiScore - m_currentScore ) / static_cast<double>( m_hiScore )
        : 0.0;
    m_bioCurator.publishInput( in );
}

void RenderWindow::playIntro()
{
    setState( State::PLAY );
    m_mediaManager->playIntro();
}

void RenderWindow::loadLevel( unsigned short level )
{
    try
    {
        // Latest Curator state for the Bio-AI Level Architect (watchdog tier and level genome).
        if ( m_bioCurator.isRunning() )
        {
            m_curatorAdvice = m_bioCurator.pollAdvice();
            m_shapesManager->setCuratorAdvice( m_curatorAdvice );
        }
        m_shapesManager->loadLevel( level, m_stage );
        if ( m_curatorRoundRewardPending )
            m_bioCurator.raiseFlags( BioCurator::CURATOR_FLAG_REWARD );
        m_curatorRoundRewardPending = false;
        // New level only: a same-level retry after a breach must not re-arm ProtocolRisk.
        if ( level != m_currentLevel && m_soundManager )
            m_soundManager->resetCuratorVoiceRound();
        m_currentLevel = level;
        // After a Game Over / stage reset the cleared telemetry is published only now, once the
        // shapes carry the new stage and the score telemetry has been re-synced.
        if ( m_curatorResetSnapshotPending )
        {
            m_curatorResetSnapshotPending = false;
            publishBioCuratorSnapshot();
        }
        m_newRecordInRound = false;
        m_roundFinishedAwaitingNext = false;
        m_highSpeedTriggeredInRound = false;
        m_highSpeedCapture.reset();
        m_roundBreaches.onNewLevel(); // retries go through retryCurrentRound()
        if ( m_stage >= 1u && level == 1u && m_state != State::PLAY )
        {
            const std::string escMsg = m_telemetry.tryEmit(
                StageDirector::TelemetryEvent::StageEscalation,
                m_stage,
                m_hudStatus.hasTransient() );
            if ( !escMsg.empty() )
            {
                m_hudStatus.showTransient( escMsg, 2.4 );
                if ( m_soundManager )
                    m_soundManager->playCuratorVoice( CuratorVoiceId::Escalation );
            }
        }
        if ( m_soundManager && m_state != State::PLAY )
            m_soundManager->playMusic( level );
    }
    catch ( const stage_complete_exception& )
    {
        m_curatorRoundRewardPending = false;
        QueueEvent( new wxCommandEvent( wxEVT_STAGE_FINISHED ) );
    }
}

void RenderWindow::retryCurrentRound()
{
    if ( !m_shapesManager )
        return;
    m_roundBreaches.onRetry();
    m_highSpeedCapture.reset();
    m_newRecordInRound = false;
    m_roundFinishedAwaitingNext = false;
    m_highSpeedTriggeredInRound = false;
    // No resetCuratorVoiceRound() here: a same-level retry must not re-arm ProtocolRisk.
    if ( !m_shapesManager->resetForRetry() )
    {
        // Defensive: no live brick left means the round is already won, so advance instead of
        // waiting for a launch that could never finish the level.
        QueueEvent( new wxCommandEvent( wxEVT_ROUND_COMPLETED ) );
    }
}

void RenderWindow::resetBallSpeed()
{
    if ( m_shapesManager )
        m_shapesManager->resetBallSpeed();
    // Game Over / new stage: the cleared telemetry (no breach state leaking into Stage 1) is
    // published by the next loadLevel(), after the new stage and score are in place.
    m_curatorResetSnapshotPending = true;
    if ( m_soundManager )
        m_soundManager->resetCuratorVoiceRound();
    m_stageIncidents = 0;
    if ( m_shapesManager )
        m_shapesManager->setStageIncidents( 0 );
    m_impactFeedback.reset();
    m_hudStatus.clearTransient();
    m_highSpeedCapture.reset();
    m_telemetry.reset();
    m_newRecordInRound = false;
    m_roundFinishedAwaitingNext = false;
    m_highSpeedTriggeredInRound = false;
    m_roundBreaches.onNewLevel();
}

void RenderWindow::resetStage()
{
    m_stage = 0;
}

void RenderWindow::syncScoreTelemetry( uint32_t currentScore, uint32_t hiScore, bool newRecord )
{
    m_currentScore = currentScore;
    m_hiScore = hiScore;
    if ( newRecord )
    {
        m_newRecordInRound = true;
        m_hudStatus.showTransient( "NEW RECORD", 2.6 );
        if ( m_state == State::RUN && m_roundFinishedAwaitingNext && !m_highSpeedTriggeredInRound )
        {
            m_highSpeedCapture.trigger();
            m_highSpeedTriggeredInRound = true;
            if ( m_soundManager )
                m_soundManager->duckMusicTemporarily( 0.6 );
        }
    }
}

void RenderWindow::resetSimulationTiming()
{
    if ( m_timer )
        m_timer->start();
    m_sleptSinceLastStep = false;
    FramePacing::resetFrameTiming( m_framePacer );
    FramePacing::resetFixedStep( m_fixedStep );
    if ( m_shapesManager )
    {
        m_shapesManager->syncPreviousState();
        m_shapesManager->setRenderAlpha( 1.0f );
    }
}

void RenderWindow::start()
{
    setState( State::NEWROUND );
    m_isRunning = true;
    m_impactFeedback.reset();
    m_highSpeedCapture.reset();
    m_telemetry.reset();
    m_newRecordInRound = false;
    m_roundFinishedAwaitingNext = false;
    m_highSpeedTriggeredInRound = false;
    resetSimulationTiming();
    if ( m_soundManager )
    {
        m_soundManager->resetCuratorVoiceRound();
        m_soundManager->playMusic( m_currentLevel );
    }
}

void RenderWindow::triggerLaunch()
{
    if ( m_state == State::LAUNCHING || m_state == State::COUNTDOWN )
        return;

    if ( m_state == State::RUN )
    {
        // Ignore stray key-repeat / queued Space right after the countdown finishes.
        const auto sinceLaunchMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - m_lastLaunchTime ).count();
        if ( sinceLaunchMs >= 0 && sinceLaunchMs < 350 )
            return;
    }

    if ( m_state == State::NEWROUND || m_state == State::RUN || m_state == State::PAUSE )
    {
        switchRun();
        resetSimulationTiming();
        wxWakeUpIdle();
    }
}

void RenderWindow::stop()
{
    releaseMouseLock();
    if ( m_shapesManager )
        m_shapesManager->clearPaddleKeys();
    m_isRunning = false;
    m_impactFeedback.reset();
    m_hudStatus.clearTransient();
    m_highSpeedCapture.reset();
    m_telemetry.reset();
    m_newRecordInRound = false;
    m_roundFinishedAwaitingNext = false;
    m_highSpeedTriggeredInRound = false;
    if ( m_mediaManager )
    {
        ensureContextCurrent();
        m_mediaManager->reset();
    }
    if ( m_soundManager )
    {
        m_soundManager->stopLaunchAudio();
        m_soundManager->stopMusic();
        m_soundManager->stopCuratorVoice();
    }
    m_bioCurator.stop();
    m_curatorAdvice = BioCurator::CuratorAdvice {};
    if ( m_shapesManager )
        m_shapesManager->setCuratorAdvice( m_curatorAdvice );
    Unbind( wxEVT_IDLE, &RenderWindow::onIdle, this );
}

void RenderWindow::switchRun()
{
    if ( !m_isRunning || m_state == State::LAUNCHING || m_state == State::COUNTDOWN )
        return;

    if ( m_state == State::NEWROUND )
    {
        wxCommandEvent lounchPressedEvent( wxEVT_LAUNCH_PRESSED );
        ProcessWindowEvent( lounchPressedEvent );

        if ( m_soundManager )
            m_soundManager->playSiren();

        setState( State::LAUNCHING );
        return;
    }

    if ( m_shapesManager->isRunning() )
    {
        m_shapesManager->pause();
        setState( State::PAUSE );
    }
    else
    {
        m_shapesManager->run( false );
        setState( State::RUN );
    }
}

// Single state transition point: every phase change re-evaluates the chamber handle lock.
void RenderWindow::setState( State next )
{
    m_state = next;
    syncMouseLock();
}

InputPolicy::GamePhase RenderWindow::toInputPhase( State state ) noexcept
{
    switch ( state )
    {
        case State::HELP:
            return InputPolicy::GamePhase::Help;
        case State::PLAY:
            return InputPolicy::GamePhase::Play;
        case State::RUN:
            return InputPolicy::GamePhase::Run;
        case State::PAUSE:
            return InputPolicy::GamePhase::Pause;
        case State::LAUNCHING:
            return InputPolicy::GamePhase::Launching;
        case State::COUNTDOWN:
            return InputPolicy::GamePhase::Countdown;
        case State::NEWROUND:
            return InputPolicy::GamePhase::NewRound;
        case State::FINISHED:
            return InputPolicy::GamePhase::Finished;
    }
    return InputPolicy::GamePhase::Play;
}

bool RenderWindow::isCursorInsideClient() const
{
    return GetClientRect().Contains( ScreenToClient( wxGetMousePosition() ) );
}

void RenderWindow::syncMouseLock()
{
    syncMouseLock( isCursorInsideClient() );
}

void RenderWindow::syncMouseLock( bool cursorInsideClient )
{
    InputPolicy::LockContext ctx {};
    ctx.phase = toInputPhase( m_state );
    ctx.isInitialized = m_isInitialized;
    ctx.isRunning = m_isRunning;
    ctx.isRobotMode = m_shapesManager && m_shapesManager->isRobotMode();
#if defined( WXFORTRESS_TESTING )
    ctx.isTestingBuild = true;
#endif
    ctx.hostActive = m_hostActive;
    ctx.windowVisible = !IsBeingDeleted() && IsShownOnScreen();
    const auto* topLevel = wxDynamicCast( wxGetTopLevelParent( this ), wxTopLevelWindow );
    ctx.windowIconized = m_hostIconized || ( topLevel && topLevel->IsIconized() );
    const wxSize clientSize = GetClientSize();
    ctx.clientWidth = clientSize.x;
    ctx.clientHeight = clientSize.y;

    const InputPolicy::LockDecision decision = InputPolicy::shouldLockMouse( ctx, cursorInsideClient, m_mouseLocked );
    if ( decision.shouldLock )
    {
        if ( !applyMouseLock() )
        {
            // Transient refusal (e.g. Win32 foreground race on toast / IME / WM_LBUTTONDOWN):
            // stay armed so the next EVT_MOTION / EVT_ENTER_WINDOW retries the lock.
            releaseMouseLock();
            m_mouseLockArmed = true;
        }
        return;
    }

    releaseMouseLock();
    m_mouseLockArmed = decision.shouldArm;
}

// Locks the handle to a 1 px rail on the paddle vertical center (Win32 ::ClipCursor) and hides it.
// Never calls CaptureMouse() / WarpPointer(): a pointer grab breaks WM hotkeys on X11 and is a no-op
// on Wayland.
bool RenderWindow::applyMouseLock()
{
#if !defined( WXFORTRESS_TESTING )
    #if defined( _WIN32 )
    // Win32 physical screen pixels only (never mixed with wx logical GetClientSize()).
    const wxWindow* top = wxGetTopLevelParent( this );
    if ( !top )
        return false;
    const HWND topHwnd = static_cast<HWND>( top->GetHWND() );
    if ( !topHwnd || ::GetForegroundWindow() != topHwnd )
        return false;

    const HWND hwnd = static_cast<HWND>( GetHWND() );
    RECT rc {};
    if ( !::GetClientRect( hwnd, &rc ) )
        return false;
    if ( ( rc.right - rc.left ) < InputPolicy::kMinLockExtentPx || ( rc.bottom - rc.top ) < InputPolicy::kMinLockExtentPx )
        return false;

    // ClipCursor RECT is half-open [left, right) x [top, bottom): no -1 adjustment needed.
    POINT topLeft { rc.left, rc.top };
    POINT bottomRight { rc.right, rc.bottom };
    if ( !::ClientToScreen( hwnd, &topLeft ) || !::ClientToScreen( hwnd, &bottomRight ) )
        return false;
    const RECT screenRc { topLeft.x, topLeft.y, bottomRight.x, bottomRight.y };

    // Multi-monitor safety (negative coordinates on left / upper monitors): clip to the monitor.
    MONITORINFO mi {};
    mi.cbSize = sizeof( mi );
    const HMONITOR monitor = ::MonitorFromWindow( hwnd, MONITOR_DEFAULTTONEAREST );
    if ( !monitor || !::GetMonitorInfoW( monitor, &mi ) )
        return false;
    RECT visibleRc {};
    if ( !::IntersectRect( &visibleRc, &screenRc, &mi.rcMonitor ) )
        return false;
    if ( ( visibleRc.right - visibleRc.left ) < InputPolicy::kMinLockExtentPx ||
         ( visibleRc.bottom - visibleRc.top ) < InputPolicy::kMinLockExtentPx )
        return false;

    // Active play reads only the X coordinate: pin the handle to the paddle center, inset by half the
    // paddle width, so the handle never leaves the paddle and has no dead zone at the walls.
    InputPolicy::PaddleRailResult rail {};
    if ( m_shapesManager )
    {
        const Shapes::Physics::Vec2 arena = m_shapesManager->arenaSize();
        const Shapes::Physics::Aabb paddle = m_shapesManager->paddleBounds();
        InputPolicy::PaddleRailInput railIn {};
        railIn.screenClient = {
            static_cast<int>( screenRc.left ), static_cast<int>( screenRc.top ),
            static_cast<int>( screenRc.right ), static_cast<int>( screenRc.bottom ) };
        railIn.visibleClient = {
            static_cast<int>( visibleRc.left ), static_cast<int>( visibleRc.top ),
            static_cast<int>( visibleRc.right ), static_cast<int>( visibleRc.bottom ) };
        railIn.arenaWidth = arena.x;
        railIn.arenaHeight = arena.y;
        railIn.paddleX = paddle.x;
        railIn.paddleY = paddle.y;
        railIn.paddleWidth = paddle.w;
        railIn.paddleHeight = paddle.h;
        rail = InputPolicy::computePaddleCenterRail( railIn );
    }

    RECT clipped = visibleRc;
    if ( rail.valid )
    {
        clipped.left = rail.clipRect.left;
        clipped.top = rail.clipRect.top;
        clipped.right = rail.clipRect.right;
        clipped.bottom = rail.clipRect.bottom;
    }
    else
    {
        // Fallback: the visible chamber, off the outer window border (still non-empty).
        ++clipped.left;
        ++clipped.top;
        --clipped.right;
        --clipped.bottom;
    }

    // Lock entry only: put the handle on the current paddle center, so the paddle never jumps on the
    // first RUN frame. A re-clip of an existing lock (self-heal, resize, move) never warps the cursor.
    if ( !m_mouseLocked && rail.valid )
        ::SetCursorPos( rail.snapX, rail.snapY );
    if ( !::ClipCursor( &clipped ) )
        return false;
    m_activeClipRect = clipped;
    #endif
    #if defined( __WXMSW__ )
    // Hide at once, on every (re)lock, without waiting for the next WM_SETCURSOR.
    ::SetCursor( nullptr );
    #else
    if ( !m_mouseLocked )
        SetCursor( wxCursor( wxCURSOR_BLANK ) );
    #endif
    m_mouseLocked = true;
    m_mouseLockArmed = false;
    return true;
#else
    return false;
#endif
}

// Idempotent: safe from stop(), the destructor and every state transition.
void RenderWindow::releaseMouseLock()
{
    if ( m_mouseLocked )
    {
#if !defined( WXFORTRESS_TESTING )
    #if defined( _WIN32 )
        ::ClipCursor( nullptr );
        m_activeClipRect = RECT {};
    #endif
        SetCursor( wxNullCursor );
    #if defined( __WXMSW__ )
        // Show the arrow at once (Pause / Game Over), but never over another window (Alt+Tab).
        POINT cursorPos {};
        if ( !IsBeingDeleted() && isCursorInsideClient() && ::GetCursorPos( &cursorPos ) &&
             ::WindowFromPoint( cursorPos ) == static_cast<HWND>( GetHWND() ) )
            ::SetCursor( ::LoadCursorW( nullptr, IDC_ARROW ) );
    #endif
#endif
        m_mouseLocked = false;
    }
    m_mouseLockArmed = false;
}

#if defined( __WXMSW__ ) && !defined( WXFORTRESS_TESTING )
WXLRESULT RenderWindow::MSWWindowProc( WXUINT message, WXWPARAM wParam, WXLPARAM lParam )
{
    if ( message == WM_SETCURSOR && m_mouseLocked && LOWORD( lParam ) == HTCLIENT )
    {
        ::SetCursor( nullptr );
        return 1;
    }
    return wxGLCanvas::MSWWindowProc( message, wParam, lParam );
}
#endif

// Self-healing lock: Windows may silently drop or widen the ClipCursor rect (UAC prompt, Ctrl+Alt+Del,
// another app calling ClipCursor) without any focus event while m_mouseLocked stays true.
void RenderWindow::ensureMouseClipIntact()
{
#if defined( _WIN32 ) && !defined( WXFORTRESS_TESTING )
    if ( !m_mouseLocked )
        return;
    const wxWindow* top = wxGetTopLevelParent( this );
    if ( !top )
        return;
    const HWND topHwnd = static_cast<HWND>( top->GetHWND() );
    if ( !topHwnd || ::GetForegroundWindow() != topHwnd )
    {
        pauseForDeactivation();
        return;
    }
    RECT currentClip {};
    if ( !::GetClipCursor( &currentClip ) || !::EqualRect( &currentClip, &m_activeClipRect ) )
    {
        if ( !applyMouseLock() )
        {
            releaseMouseLock();
            m_mouseLockArmed = true;
        }
    }
#endif
}

// RUN -> PAUSE on focus loss / deactivation / minimize (never a toggle: repeated calls are no-ops).
void RenderWindow::pauseForDeactivation()
{
    // Drop held arrow keys first: key-up events are never delivered to an inactive window, and Robot /
    // NEWROUND / LAUNCHING / COUNTDOWN return early below without pausing.
    if ( m_shapesManager )
        m_shapesManager->clearPaddleKeys();
    releaseMouseLock();
    if ( !m_shapesManager ||
         !InputPolicy::shouldAutoPauseOnDeactivation(
             toInputPhase( m_state ), m_isRunning, IsBeingDeleted(), m_shapesManager->isRobotMode() ) )
        return;

    m_shapesManager->pause();
    setState( State::PAUSE );
    resetSimulationTiming();
    // Duck the music now: onIdle() may sleep in PAUSE without RequestMore().
    if ( m_soundManager )
        m_soundManager->setMusicDucked( true );
    Refresh( false );
    wxWakeUpIdle();
}

void RenderWindow::onHostActivated()
{
    m_hostActive = true;
    m_hostIconized = false;
    syncMouseLock();
}

void RenderWindow::onHostDeactivated()
{
    m_hostActive = false;
    pauseForDeactivation();
}

void RenderWindow::onHostIconized( bool iconized )
{
    m_hostIconized = iconized;
    if ( iconized )
    {
        pauseForDeactivation();
        return;
    }
    syncMouseLock();
}

void RenderWindow::onHostMoved()
{
    // The window may now sit on a monitor with another refresh rate.
    refreshNominalDisplayPeriod();
    // The clip rect is in screen pixels: recompute it after a move / DPI change.
    if ( m_mouseLocked )
        syncMouseLock();
}

void RenderWindow::resize( const wxSize &size )
{
    if ( size.x < 1 || size.y < 1 )
        return;

    if ( m_isInitialized )
        ensureContextCurrent();

    const wxSize physSize = size * GetContentScaleFactor();
    const GLsizei vpW = ( std::max<GLsizei> )( 1, static_cast<GLsizei>( physSize.GetWidth() ) );
    const GLsizei vpH = ( std::max<GLsizei> )( 1, static_cast<GLsizei>( physSize.GetHeight() ) );
    GL_CHECK( glViewport( 0, 0, vpW, vpH ) );

    const auto &projection =
        glm::ortho( 0.0f, static_cast< float >( size.GetWidth() ), 0.0f, static_cast< float >( size.GetHeight() ), -1.0f, 1.0f );

    if ( m_textRenderer )
        m_textRenderer->resize( projection );

    if ( m_spriteRenderer )
        m_spriteRenderer->resize( projection );

    if ( m_overlay )
        m_overlay->resize( size );

    if ( m_shapesManager )
        m_shapesManager->resize( size, projection );

    if ( m_mediaManager )
        m_mediaManager->resize( size );
}

void RenderWindow::onPaint( wxPaintEvent & )
{
    wxPaintDC dc( this );
    render();
}

void RenderWindow::onIdle( wxIdleEvent &event )
{
    const auto* topLevel = wxDynamicCast( wxGetTopLevelParent( this ), wxTopLevelWindow );
    if ( !IsShownOnScreen() || ( topLevel && topLevel->IsIconized() ) )
    {
        // Safety net if the host was minimized / hidden without EVT_ICONIZE reaching MainFrame.
        releaseMouseLock();
        if ( m_shapesManager )
            m_shapesManager->clearPaddleKeys();
        if ( m_mediaManager )
            m_mediaManager->cancelSkipHold();
        resetSimulationTiming();
        wxMilliSleep( 25 );
        event.RequestMore();
        return;
    }

    if ( m_state == State::PLAY )
    {
        const bool presented = render();
        if ( m_useDwmPacing )
        {
            if ( !waitForVBlank() )
                wxMilliSleep( 4 );
        }
        else if ( !presented )
        {
            wxMilliSleep( 4 );
        }

        event.RequestMore();
        return;
    }

    const double elapsedSec = m_timer->getElapsedTimeInSec();
    m_elapsedTime = elapsedSec * 1000.0;
    if ( FramePacing::shouldStep( m_framePacer, elapsedSec ) )
    {
        m_timer->start();
        // A frame stretched by idle sleeps is not evidence of a blocking present (-1 = ignore).
        const double frameElapsedMs = m_sleptSinceLastStep ? -1.0 : elapsedSec * 1000.0;
        m_sleptSinceLastStep = false;
        const double dtSec = FramePacing::computeStepDt( m_framePacer, elapsedSec );

        m_impactFeedback.step( dtSec );
        m_hudStatus.step( dtSec );
        m_telemetry.step( dtSec );
        if ( m_state == State::RUN && !m_impactFeedback.isHitStopActive() )
            m_highSpeedCapture.step( dtSec );
        if ( m_state == State::RUN )
            tickBioCurator( dtSec );

        if ( m_soundManager )
        {
            const bool shouldDuck = ( m_state == State::PAUSE );
            m_soundManager->setMusicDucked( shouldDuck );
            const float resScale = ( m_shapesManager && m_state == State::RUN )
                ? m_shapesManager->resonanceMusicDuckScale()
                : 1.0f;
            m_soundManager->setResonanceDuckScale( resScale );
            m_soundManager->updateMusic( dtSec );
        }
        if ( m_state == State::LAUNCHING )
        {
            if ( !m_soundManager || !m_soundManager->isLaunchAudioPlaying() )
            {
                wxCommandEvent roundStartedEvent( wxEVT_NEW_ROUND_STARTED );
                ProcessWindowEvent( roundStartedEvent );

                setState( State::COUNTDOWN );
                m_countDown = 3;
                if ( m_soundManager )
                    m_soundManager->playCountdown();
            }
        }
        else if ( m_state == State::COUNTDOWN )
        {
            if ( !m_soundManager || !m_soundManager->isLaunchAudioPlaying() )
            {
                if ( m_countDown > 1 )
                {
                    --m_countDown;
                    if ( m_soundManager )
                        m_soundManager->playCountdown();
                }
                else
                {
                    m_countDown = 0;
                    // Host deactivated during LAUNCHING / COUNTDOWN: the round enters stasis
                    // right after the launch, so the rocket is not fired into the background.
                    const bool pauseOnLaunch = ( !m_hostActive || m_hostIconized ) &&
                        InputPolicy::shouldAutoPauseOnDeactivation(
                            InputPolicy::GamePhase::Run, m_isRunning, IsBeingDeleted(),
                            m_shapesManager && m_shapesManager->isRobotMode() );
                    if ( m_soundManager )
                    {
                        m_soundManager->stopLaunchAudio();
                        if ( !pauseOnLaunch )
                            m_soundManager->playRocket();
                    }
                    // Fresh advice right before launch: the speed scale already reflects any
                    // breach raised during NEWROUND / COUNTDOWN (no stale pre-breach advice).
                    if ( m_bioCurator.isRunning() )
                    {
                        m_curatorAdvice = m_bioCurator.pollAdvice();
                        if ( m_shapesManager )
                            m_shapesManager->setCuratorAdvice( m_curatorAdvice );
                    }
                    m_curatorAccumSec = 0.0;
                    if ( m_shapesManager )
                        m_shapesManager->run( true );
                    setState( State::RUN );
                    m_lastLaunchTime = std::chrono::steady_clock::now();
                    FramePacing::resetFixedStep( m_fixedStep );
                    if ( m_shapesManager )
                        m_shapesManager->setRenderAlpha( 1.0f );
                    if ( pauseOnLaunch )
                        pauseForDeactivation();
                }
            }
        }
        if ( m_shapesManager &&
             !m_impactFeedback.isHitStopActive() &&
             ( m_state == State::NEWROUND || m_state == State::LAUNCHING ||
               m_state == State::COUNTDOWN || m_state == State::RUN ) )
        {
            constexpr FramePacing::FixedStepConfig kFixedCfg {};
            const double simDtSec = dtSec * m_highSpeedCapture.timeScale();
            const int fixedSteps = FramePacing::consumeFixedSteps( m_fixedStep, simDtSec, kFixedCfg );
            const bool wasRunning = m_shapesManager->isRunning();
            for ( int step = 0; step < fixedSteps; ++step )
            {
                m_shapesManager->update( kFixedCfg.fixedDtSec, fixedSteps - step );
                StageDirector::HighSpeedCaptureContext finish {};
                if ( m_shapesManager->consumeRoundFinishTelemetry( finish ) )
                {
                    m_roundFinishedAwaitingNext = true;
                    finish.newRecordInRound = m_newRecordInRound;
                    finish.roundBreaches = m_roundBreaches.breaches;
                    if ( StageDirector::shouldTriggerHighSpeedCapture( finish ) )
                    {
                        m_highSpeedCapture.trigger();
                        m_highSpeedTriggeredInRound = true;
                        m_hudStatus.showTransient( StageDirector::kHighSpeedCaptureBanner, 2.2 );
                        if ( m_soundManager )
                            m_soundManager->duckMusicTemporarily( 0.6 );
                    }
                }
                bool isMaxOrFinal = false;
                if ( m_shapesManager->consumePendingImpact( isMaxOrFinal ) )
                {
                    m_impactFeedback.triggerThresholdImpact( isMaxOrFinal );
                    FramePacing::resetFixedStep( m_fixedStep );
                    m_shapesManager->syncPreviousState();
                    break;
                }
                if ( wasRunning && !m_shapesManager->isRunning() )
                {
                    FramePacing::resetFixedStep( m_fixedStep );
                    break;
                }
            }
            m_shapesManager->setRenderAlpha( static_cast<float>( m_fixedStep.alpha ) );
        }
        if ( m_useDwmPacing )
        {
            render();
            const auto syncStart = std::chrono::steady_clock::now();
            const bool syncOk = waitForVBlank();
            const double syncMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - syncStart ).count();
            // The whole frame duration lets a working DwmFlush() on 120/144 Hz (or after a heavy
            // 60 Hz frame) hold external pacing even though the flush itself waited < 2 ms.
            FramePacing::recordSyncDuration( m_framePacer, syncOk, syncMs, FramePacing::Config {}, frameElapsedMs );
            if ( !m_framePacer.paceExternally )
            {
                m_useDwmPacing = false;
#if defined( _WIN32 )
                if ( wglSwapIntervalEXT )
                    wglSwapIntervalEXT( 1 );
#endif
            }
        }
        else
        {
            const auto presentStart = std::chrono::steady_clock::now();
            render();
            const double presentMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - presentStart ).count();
            FramePacing::recordSyncDuration( m_framePacer, true, presentMs, FramePacing::Config {}, frameElapsedMs );
        }

        const bool isStaticState = ( m_state == State::PAUSE || m_state == State::HELP );
        const bool musicTransitioning = m_soundManager && m_soundManager->isMusicGainTransitioning();
        const bool hudOrFeedbackActive = m_impactFeedback.isActive() || m_hudStatus.hasTransient();
        if ( isStaticState && !musicTransitioning && !hudOrFeedbackActive )
            return;
    }
    else
    {
        wxMilliSleep( FramePacing::computeSleepMs( m_framePacer, elapsedSec ) );
        m_sleptSinceLastStep = true;
    }

    event.RequestMore();
}

void RenderWindow::renderHud()
{
    if ( !m_textRenderer )
        return;

    const float flashAlpha = m_impactFeedback.flashAlpha();
    if ( flashAlpha > 0.001f )
    {
        m_textRenderer->drawSensorFlash( m_impactFeedback.flashColor, flashAlpha );
    }

    const wxSize clientSize = GetClientSize();
    if ( clientSize.x < 100 || clientSize.y < 100 )
        return;

    // Top free black strip above bricks (max brick top is 540 px on 800x729) -> <= 2 active HUD zones.
    // Matches the Help page and post-5th-level report style verbatim: Font.png (OLD), 11x15.25 native cell size.
    constexpr glm::vec2 kHudCharSize { 11.f, 15.25f };
    constexpr float kMarginX = 18.0f;
    const float hudY = static_cast<float>( clientSize.y ) - 28.0f;

    const bool isPaused = ( m_state == State::PAUSE );
    const unsigned int mult = m_shapesManager ? m_shapesManager->resonanceMultiplier() : 1u;
    // Zone 1 is hidden in stasis: RESONANCE xN would overlap Pause.png in the top-left corner.
    const bool showZone1 = ( mult >= 2u ) && !isPaused;
    const bool isRobot = m_shapesManager && m_shapesManager->isRobotMode();
    const std::string protocolHud = m_shapesManager ? m_shapesManager->activeProtocolHudText() : std::string {};
    // Launch hint strictly in NEWROUND (never LAUNCHING / COUNTDOWN), lowest Zone 2 priority.
    const bool showLaunchHint = ( m_state == State::NEWROUND );
    const Resonance::HudStatus::DisplayLine zone2 =
        m_hudStatus.resolveZone2( isRobot, m_currentScore, m_hiScore, protocolHud, isPaused, showLaunchHint );
    const bool showZone2 = zone2.visible && !zone2.text.empty();
    if ( !showZone1 && !showZone2 )
        return;

    m_textRenderer->selectFontType( TextRendererFont::OLD );

    // Font.png has opaque black glyph cells (A=255): additive blending is pixel-exact identical on black
    // and prevents an opaque black cutout box if the ball or particles pass through the top strip.
    GL_CHECK( glBlendFunc( GL_ONE, GL_ONE ) );

    // Zone 1 (top-left, priority): active plasma resonance multiplier x2..x8
    float zone1RightX = 0.0f;
    if ( showZone1 )
    {
        const std::string resText = "RESONANCE x" + std::to_string( mult );
        m_textRenderer->print( resText, { kMarginX, hudY }, kHudCharSize );
        zone1RightX = kMarginX + static_cast<float>( resText.size() ) * kHudCharSize.x;
    }

    // Zone 2 (top-right, contextual): transient event (2-3s) overrides persistent status
    if ( showZone2 )
    {
        const float textWidth = static_cast<float>( zone2.text.size() ) * kHudCharSize.x;
        const float posX = ( std::max )( kMarginX, static_cast<float>( clientSize.x ) - textWidth - kMarginX );
        if ( zone1RightX <= 0.0f || posX >= zone1RightX + 16.0f )
            m_textRenderer->print( zone2.text, { posX, hudY }, kHudCharSize );
    }

    GL_CHECK( glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA ) );
}

bool RenderWindow::render()
{
    if ( !IsShown() || !m_mediaManager )
        return false;

    if ( m_state == State::PLAY )
    {
        if ( m_mediaManager->needRefresh() )
        {
            ensureContextCurrent();
            GL_CHECK( glClear( GL_COLOR_BUFFER_BIT ) );

            m_mediaManager->renderFrame();

            SwapBuffers();
            return true;
        }

        return false;
    }

    ensureContextCurrent();
    GL_CHECK( glClear( GL_COLOR_BUFFER_BIT ) );

    switch ( m_state )
    {
        case State::NEWROUND:
        case State::LAUNCHING:
        case State::RUN:
            m_shapesManager->renderFrame();
            renderHud();
        break;

        case State::PAUSE:
            m_shapesManager->renderFrame();
            m_overlay->showPause();
            renderHud();
        break;

        case State::COUNTDOWN:
            m_shapesManager->renderFrame();
            m_overlay->showCountDown( m_countDown );
            renderHud();
        break;

        case State::HELP:
        case State::FINISHED:
            m_textRenderer->renderFrame();
        break;

        default :
        break;
    }

    SwapBuffers();
    return true;
}

void RenderWindow::onSize( wxSizeEvent &event )
{
    event.Skip();
    
    // If this window is not fully initialized, dismiss this event
    if ( !IsShownOnScreen() )
        return;

    if ( !m_isInitialized )
    {
        if ( SetCurrent( *m_context ) )
        {
#if ( defined( __linux__ ) || defined( __LINUX__ ) ) && ( !defined( wxUSE_GLCANVAS_EGL ) || !wxUSE_GLCANVAS_EGL )
            cacheBoundGlxContext();
#endif
            initializeGLEW();
            setupGraphics();

            // set render-specific controls
            m_textRenderer = std::make_shared<TextRenderer>( this );
            m_soundManager = std::make_shared<SoundManager>();
            m_mediaManager = std::make_shared<MediaManager>( this, m_textRenderer );

            m_isInitialized = true;

            resize( event.GetSize() );
            
            QueueEvent( new wxCommandEvent( wxEVT_WND_INITIALIZED ) );

            return;
        }
        throw std::runtime_error( "Unable to set context current." );
    }

    // A resize may realize a new GL drawable: drop the cached binding so resize() rebinds and
    // re-caches through ensureContextCurrent().
#if ( defined( __linux__ ) || defined( __LINUX__ ) ) && ( !defined( wxUSE_GLCANVAS_EGL ) || !wxUSE_GLCANVAS_EGL )
    m_boundGlxContext = nullptr;
    m_boundGlxDrawable = 0;
#endif
    resize( event.GetSize() );
    syncMouseLock();
}

void RenderWindow::onMouseMove( wxMouseEvent &event )
{
    if ( m_shapesManager &&
         ( m_state == State::RUN || m_state == State::NEWROUND ||
           m_state == State::LAUNCHING || m_state == State::COUNTDOWN ) )
    {
        m_shapesManager->setPaddleMouseX( static_cast<float>( event.GetX() ) );
    }
    if ( m_mouseLockArmed )
        syncMouseLock( GetClientRect().Contains( event.GetPosition() ) );
    else if ( m_mouseLocked )
        ensureMouseClipIntact();
    event.Skip();
}

void RenderWindow::onMouseEnter( wxMouseEvent &event )
{
    if ( m_mouseLockArmed )
        syncMouseLock( GetClientRect().Contains( event.GetPosition() ) );
    event.Skip();
}

// The cursor should never leave the board while locked: re-clip at once if the OS dropped the clip.
void RenderWindow::onMouseLeave( wxMouseEvent &event )
{
    if ( m_mouseLocked )
        ensureMouseClipIntact();
    event.Skip();
}

// Classic LMB: launch a new round, release Mag-Lock in RUN, resume from stasis (PAUSE).
void RenderWindow::onLeftDown( wxMouseEvent &event )
{
    const bool inside = GetClientRect().Contains( event.GetPosition() );
    const InputPolicy::LeftClickAction action = InputPolicy::resolveLeftClickAction(
        toInputPhase( m_state ), inside, m_shapesManager && m_shapesManager->hasMagLockedBalls() );

    switch ( action )
    {
        case InputPolicy::LeftClickAction::LaunchRound:
        case InputPolicy::LeftClickAction::ResumeFromPause:
            SetFocus();
            triggerLaunch();
        break;

        case InputPolicy::LeftClickAction::ReleaseMagLock:
            if ( m_shapesManager->releaseMagLockedBalls() && m_soundManager )
                m_soundManager->playMagRelease();
            // RUN only: the idle loop presents the next frame, no extra WM_PAINT.
            wxWakeUpIdle();
        break;

        case InputPolicy::LeftClickAction::Ignore:
            event.Skip();
        break;
    }
}

void RenderWindow::onKeyPressed( wxKeyEvent &event )
{
    if ( event.AltDown() )
    {
        event.Skip();
        return;
    }

    // Arrow keys are tracked from key events (no per-tick wxGetKeyState() X11 round trip).
    if ( m_shapesManager )
    {
        if ( event.GetKeyCode() == WXK_LEFT )
            m_shapesManager->setPaddleKeyLeft( true );
        if ( event.GetKeyCode() == WXK_RIGHT )
            m_shapesManager->setPaddleKeyRight( true );
    }

    if ( m_state != State::PLAY && ( event.GetKeyCode() == 'M' || event.GetKeyCode() == 'm' ) )
    {
        if ( m_soundManager )
            m_soundManager->toggleMusicMute();
        wxWakeUpIdle();
        return;
    }

    if ( m_shapesManager &&
         ( m_state == State::RUN || m_state == State::PAUSE || m_state == State::NEWROUND ||
           m_state == State::LAUNCHING || m_state == State::COUNTDOWN ) &&
         ( event.GetKeyCode() == 'A' || event.GetKeyCode() == 'a' ) )
    {
        const bool enabled = m_shapesManager->toggleRobotMode();
        if ( m_soundManager )
        {
            m_soundManager->playRobotToggle( enabled );
            m_soundManager->playCuratorVoice( enabled ? CuratorVoiceId::RobotOn : CuratorVoiceId::RobotOff );
        }
        if ( enabled )
            m_hudStatus.clearTransient();
        syncMouseLock();
        // Only the static stasis frame needs a repaint; RUN / NEWROUND / LAUNCHING / COUNTDOWN render in onIdle().
        if ( m_state == State::PAUSE )
            Refresh( false );
        wxWakeUpIdle();
        return;
    }

    switch ( m_state )
    {
        case State::PLAY:
            if ( event.GetKeyCode() == 'R' ||
                 event.GetKeyCode() == 'r' )
            {
                if ( m_mediaManager )
                    m_mediaManager->onSkipKeyDown();
            }
        break;

        case State::HELP:
            if ( event.GetKeyCode() == WXK_ESCAPE )
            {
                setState( m_prevState );
                resetSimulationTiming();
                if ( m_soundManager )
                    m_soundManager->playMusic( m_currentLevel );
                Refresh( false );
                wxWakeUpIdle();
            }
        break;

        case State::RUN:
        case State::PAUSE:
        case State::NEWROUND:
        {
            switch ( event.GetKeyCode() )
            {
                case WXK_SPACE:
                {
                    if ( m_state == State::RUN && m_shapesManager && m_shapesManager->hasMagLockedBalls() )
                    {
                        if ( m_shapesManager->releaseMagLockedBalls() && m_soundManager )
                            m_soundManager->playMagRelease();
                        wxWakeUpIdle();
                    }
                    else
                    {
                        triggerLaunch();
                    }
                }
                break;

                case WXK_F1:
                {
                    if ( m_state == State::RUN )
                    {
                        switchRun();
                        resetSimulationTiming();
                    }
                    m_prevState = m_state;

                    m_textRenderer->selectFontType( TextRendererFont::OLD );
                    m_textRenderer->switchToHelpState();
                    setState( State::HELP );
                    if ( m_soundManager )
                        m_soundManager->playHelpMusic();
                    Refresh( false );
                    wxWakeUpIdle();
                }
                break;

                case WXK_ESCAPE:
                    m_parent->Close();
                break;

                default:
                break;
            }
        }
        break;

        case State::LAUNCHING:
        case State::COUNTDOWN:
            if ( event.GetKeyCode() == WXK_ESCAPE )
                m_parent->Close();
        break;

        case State::FINISHED:
        {
            if ( event.GetKeyCode() == 'Y' ||
                event.GetKeyCode() == 'y' )
            {
                if ( m_soundManager )
                    m_soundManager->stopCuratorVoice();
                m_stageIncidents = 0;
                if ( m_shapesManager )
                    m_shapesManager->setStageIncidents( 0 );
                setState( State::NEWROUND );
                resetSimulationTiming();
                QueueEvent( new wxCommandEvent( wxEVT_RESET ) );
                wxWakeUpIdle();

                break;
            }

            if ( event.GetKeyCode() == 'N' ||
                event.GetKeyCode() == 'n' )
                m_parent->Close();
        }
        break;
    }
}

void RenderWindow::onKeyReleased( wxKeyEvent &event )
{
    // Always clear, whatever the state or modifiers, so an arrow key can never stick.
    if ( m_shapesManager )
    {
        if ( event.GetKeyCode() == WXK_LEFT )
            m_shapesManager->setPaddleKeyLeft( false );
        if ( event.GetKeyCode() == WXK_RIGHT )
            m_shapesManager->setPaddleKeyRight( false );
    }
    if ( event.GetKeyCode() == 'R' || event.GetKeyCode() == 'r' )
    {
        if ( m_mediaManager )
            m_mediaManager->onSkipKeyUp();
    }
    event.Skip();
}

void RenderWindow::onKillFocus( wxFocusEvent &event )
{
    if ( m_mediaManager )
        m_mediaManager->cancelSkipHold();
    pauseForDeactivation();
    event.Skip();
}

void RenderWindow::onScoreIncreased( wxCommandEvent &event )
{
    const long streakRaw = event.GetExtraLong();
    const unsigned int streak = streakRaw > 0 ? static_cast<unsigned int>( streakRaw ) : 1u;
    const float pitch = Resonance::pitchForStreak( streak );
    if ( m_soundManager )
        m_soundManager->playDestroyBrick( pitch );
    event.Skip();
}

void RenderWindow::onPaddleContact( wxCommandEvent &event )
{
    if ( !m_soundManager )
        return;

    const int pitchPct = event.GetInt();
    const float pitch = ( pitchPct > 0 )
        ? std::clamp( static_cast<float>( pitchPct ) / 100.0f, 0.5f, 2.0f )
        : 1.0f;

    if ( event.GetEventType() == wxEVT_PING )
        m_soundManager->playPing( pitch );
    else if ( event.GetEventType() == wxEVT_PONG )
        m_soundManager->playPong( pitch );
}

void RenderWindow::onArmorHit( wxCommandEvent& )
{
    if ( m_soundManager )
        m_soundManager->playArmorHit( 1.25f );
}

void RenderWindow::onProtocolActivated( wxCommandEvent &event )
{
    const auto kind = static_cast<AiProtocols::ProtocolKind>( event.GetInt() );
    const char* banner = AiProtocols::activationBanner( kind );
    if ( banner && banner[ 0 ] != '\0' )
        m_hudStatus.showTransient( banner, 2.0 );
    if ( m_soundManager )
    {
        const bool risky = AiProtocols::isRiskyProtocol( kind );
        m_soundManager->playProtocolActivate( risky );
        // Voice only on the entry edge into a risky state (ExtraLong != 0), not on chained pickups.
        if ( risky && event.GetExtraLong() != 0L )
            m_soundManager->playCuratorVoice( CuratorVoiceId::ProtocolRisk );
    }
}

void RenderWindow::onTelemetrySignal( wxCommandEvent &event )
{
    const auto ev = static_cast<StageDirector::TelemetryEvent>( event.GetInt() );
    const std::string msg = m_telemetry.tryEmit( ev, m_stage, m_hudStatus.hasTransient() );
    if ( msg.empty() )
        return;
    m_hudStatus.showTransient( msg, 2.2 );
    if ( !m_soundManager )
        return;
    if ( ev == StageDirector::TelemetryEvent::PlasmaPeak )
        m_soundManager->playCuratorVoice( CuratorVoiceId::PlasmaPeak );
    if ( ev == StageDirector::TelemetryEvent::VectorCut )
        m_soundManager->playCuratorVoice( CuratorVoiceId::VectorCut );
}

void RenderWindow::onRoundCompleted( wxCommandEvent &event )
{
    // REWARD is raised by the loadLevel() that follows (same dispatch), unless that load ends
    // the stage: onStageFinished() then rewards once, so Level 5 is never rewarded twice.
    m_curatorRoundRewardPending = true;
    m_highSpeedCapture.reset();
    m_newRecordInRound = false;
    m_roundFinishedAwaitingNext = false;
    m_highSpeedTriggeredInRound = false;
    m_soundManager->playLevelComplete();
    setState( State::NEWROUND );
    resetSimulationTiming();

    render();

    event.Skip();
}

void RenderWindow::onBallLost( wxCommandEvent &event )
{
    m_bioCurator.raiseFlags( BioCurator::CURATOR_FLAG_PUNISH | BioCurator::CURATOR_FLAG_LIFE_LOST );
    if ( m_shapesManager )
    {
        m_shapesManager->notifyBreach();
        // Hand the breach to the worker now, so the relief latch acts before the next launch.
        publishBioCuratorSnapshot();
        m_shapesManager->stop();
    }
    ++m_stageIncidents;
    if ( m_shapesManager )
        m_shapesManager->setStageIncidents( m_stageIncidents );
    m_highSpeedCapture.reset();
    m_roundFinishedAwaitingNext = false;
    m_highSpeedTriggeredInRound = false;
    m_impactFeedback.triggerBreachFlash();
    m_hudStatus.showTransient( "INCIDENT 1844/27: BREACH", 2.8 );
    m_soundManager->playBallLost();
    // Deferred while BallLost.wav plays; cancelled if the next launch starts first.
    m_soundManager->playCuratorVoice( CuratorVoiceId::Breach );
    setState( State::NEWROUND );
    resetSimulationTiming();

    render();

    event.Skip();
}

void RenderWindow::onTextCharShow( wxCommandEvent& )
{
    m_soundManager->playCharShow();
}

void RenderWindow::onStageFinished( wxCommandEvent& )
{
    // Stage cleared: reward + one consolidation with an atomic save (never on onRoundCompleted).
    m_bioCurator.raiseFlags( BioCurator::CURATOR_FLAG_STAGE_CLEARED | BioCurator::CURATOR_FLAG_REWARD );
    m_bioCurator.requestConsolidation( true );
    m_highSpeedCapture.reset();
    m_telemetry.reset();
    m_newRecordInRound = false;
    m_roundFinishedAwaitingNext = false;
    m_highSpeedTriggeredInRound = false;
    m_textRenderer->selectFontType( TextRendererFont::OLD );
    m_textRenderer->switchToFinishState( ++m_stage, m_stageIncidents );
    setState( State::FINISHED );
    resetSimulationTiming();
    if ( m_soundManager )
    {
        m_soundManager->playVictoryMusic();
        // Spoken verdict (mirrors StageDirector::finishAssessmentLine); waits for LevelComplete.wav
        // and ducks the victory music while it speaks.
        const CuratorVoiceId verdict = ( m_stageIncidents == 0u )
            ? CuratorVoiceId::StageNominal
            : ( ( m_stageIncidents <= 2u ) ? CuratorVoiceId::StageStable : CuratorVoiceId::StageRecalibrate );
        m_soundManager->playCuratorVoice( verdict );
    }
}
