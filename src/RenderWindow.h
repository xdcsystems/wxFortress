#pragma once

#include <chrono>
#include <cstdint>
#include <memory> 
#include <wx/glcanvas.h>

#if defined( _WIN32 ) && !defined( WXFORTRESS_TESTING )
    #include <wx/msw/wrapwin.h> // RECT
#endif

#include "Common/FramePacer.hpp"
#include "Common/InputPolicy.hpp"
#include "Shapes/BioCuratorBridge.hpp"
#include "Shapes/Resonance.hpp"
#include "Shapes/StageDirector.hpp"


// Forward declarations
class Overlay;
class MediaManager;
class SoundManager;
class SpriteRenderer;
class TextRenderer;
class Timer;

namespace Shapes
{
    class ShapesManager;
}

class RenderWindow final : public wxGLCanvas
{
    public:
        enum class State : unsigned char
        {
            HELP,
            PLAY,
            RUN,
            PAUSE,
            LAUNCHING,
            COUNTDOWN,
            NEWROUND,
            FINISHED,
        };

        RenderWindow(
            wxWindow* parent,
            wxWindowID id = wxID_ANY,
            const int* attribList = nullptr,
            const wxSize& size = wxDefaultSize,
            long style = wxBORDER_NONE,
            const wxString& name = wxASCII_STR( wxPanelNameStr ),
            const wxPalette& palette = wxNullPalette );

        ~RenderWindow();

        RenderWindow( const RenderWindow& ) = delete;
        RenderWindow( RenderWindow&& ) = delete;
        RenderWindow& operator= ( const RenderWindow& ) = delete;
        RenderWindow& operator= ( RenderWindow&& ) = delete;

        void init();
        void playIntro();
        void loadLevel( unsigned short level );
        // Same-level retry after a lost life (lives > 0): keeps the surviving bricks and their HP,
        // no map reload and no music restart; the next serve waits in NEWROUND as usual.
        void retryCurrentRound();
        void resetBallSpeed();
        void resetStage();
        void syncScoreTelemetry( uint32_t currentScore, uint32_t hiScore, bool newRecord );
        void start();
        void stop();
        void triggerLaunch();

        // Host (MainFrame / App) notifications: activation, minimize and move / DPI change.
        void onHostActivated();
        void onHostDeactivated();
        void onHostIconized( bool iconized );
        void onHostMoved();

#if defined( __WXMSW__ ) && !defined( WXFORTRESS_TESTING )
    protected:
        // Hides the handle on WM_SETCURSOR while locked: no WXCURSOR_BLANK resource is required.
        WXLRESULT MSWWindowProc( WXUINT message, WXWPARAM wParam, WXLPARAM lParam ) override;
#endif

    private:
         // Event Handlers
        void onPaint( wxPaintEvent& );
        void onSize( wxSizeEvent& );
        void onKeyPressed( wxKeyEvent& );
        void onKeyReleased( wxKeyEvent& );
        void onKillFocus( wxFocusEvent& );
        void onMouseMove( wxMouseEvent& );
        void onMouseEnter( wxMouseEvent& );
        void onMouseLeave( wxMouseEvent& );
        void onLeftDown( wxMouseEvent& );
        void onWndInitialized( wxCommandEvent& );
        void onScoreIncreased( wxCommandEvent& );
        void onPaddleContact( wxCommandEvent& );
        void onArmorHit( wxCommandEvent& );
        void onProtocolActivated( wxCommandEvent& );
        void onTelemetrySignal( wxCommandEvent& );
        void onRoundCompleted( wxCommandEvent& );
        void onBallLost( wxCommandEvent& );
        void onTextCharShow( wxCommandEvent& );
        void onStageFinished( wxCommandEvent& );
        void onIdle( wxIdleEvent& );

        // Helper functions
        void resize( const wxSize& size );
        void switchRun();
        void setState( State next );
        static InputPolicy::GamePhase toInputPhase( State state ) noexcept;
        bool isCursorInsideClient() const;
        void syncMouseLock();
        void syncMouseLock( bool cursorInsideClient );
        bool applyMouseLock();
        void releaseMouseLock();
        void ensureMouseClipIntact();
        void pauseForDeactivation();
        bool render();
        void renderHud();
        void initializeGLEW();
        void setupGraphics();
        void ensureContextCurrent();
        void configureSwapAndPacing();
        void refreshNominalDisplayPeriod();
        bool waitForVBlank();
        void resetSimulationTiming();
        void startBioCurator();
        void tickBioCurator( double dtSec );
        void publishBioCuratorSnapshot();

        // Private data
        std::unique_ptr<wxGLContext> m_context;
        std::shared_ptr<SpriteRenderer> m_spriteRenderer;
        std::shared_ptr<Overlay> m_overlay;
        std::shared_ptr <TextRenderer> m_textRenderer;

        // m_soundManager must outlive m_mediaManager (OpenAL context destroyed after audio thread joins).
        std::shared_ptr <SoundManager> m_soundManager;
        std::shared_ptr <MediaManager> m_mediaManager;
        std::shared_ptr<Shapes::ShapesManager> m_shapesManager;

        std::shared_ptr<Timer> m_timer;

        double m_elapsedTime { 0 };
        FramePacing::State m_framePacer {};
        FramePacing::FixedStepState m_fixedStep {};
        Resonance::ImpactFeedback m_impactFeedback {};
        Resonance::HudStatus m_hudStatus {};
        StageDirector::HighSpeedCaptureState m_highSpeedCapture {};
        StageDirector::TelemetryState m_telemetry {};
        bool m_newRecordInRound { false };
        bool m_roundFinishedAwaitingNext { false };
        bool m_highSpeedTriggeredInRound { false };
        StageDirector::RoundBreachTracker m_roundBreaches {}; // lives lost on the current level

        uint32_t m_currentScore { 0 };
        uint32_t m_hiScore { 0 };
        unsigned short m_stage { 0 };
        unsigned int m_stageIncidents { 0 };

        bool m_isInitialized { false };
        bool m_isRunning { false };
        bool m_useDwmPacing { false };
        // An idle sleep happened since the last simulation step: that frame's duration is not
        // evidence of a blocking present and must not hold external pacing.
        bool m_sleptSinceLastStep { false };
        std::chrono::steady_clock::time_point m_lastLaunchTime;
        unsigned char m_countDown { 0 };
        unsigned short m_currentLevel { 1 };

        // BioCore Curator (enabled by default; pass -DWXFORTRESS_ENABLE_BIOCORE=OFF for a no-op stub).
        // Worker joined in stop().
        BioCurator::BioCuratorBridge m_bioCurator;
        BioCurator::CuratorAdvice m_curatorAdvice {};
        double m_curatorAccumSec { 0.0 };
        bool m_curatorRoundRewardPending { false };
        bool m_curatorResetSnapshotPending { false }; // publish once the reset level is loaded

        // Chamber handle (mouse) lock: active only in RUN while the host is focused and visible.
        bool m_mouseLocked { false };
        bool m_mouseLockArmed { false };
        bool m_hostActive { true };
        bool m_hostIconized { false };
#if defined( _WIN32 ) && !defined( WXFORTRESS_TESTING )
        RECT m_activeClipRect {}; // screen rect last passed to ::ClipCursor (zeroed on release)
#endif
#if ( defined( __linux__ ) || defined( __LINUX__ ) ) && ( !defined( wxUSE_GLCANVAS_EGL ) || !wxUSE_GLCANVAS_EGL )
        // GLXContext / GLXDrawable bound by the last SetCurrent() (wxGLContext hides them on X11).
        const void* m_boundGlxContext { nullptr };
        unsigned long m_boundGlxDrawable { 0 };
        void cacheBoundGlxContext();
#endif

        State m_state { State::PLAY };
        State m_prevState { State::NEWROUND };

        wxDECLARE_EVENT_TABLE();
};
