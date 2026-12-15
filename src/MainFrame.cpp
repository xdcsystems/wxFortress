// For compilers that support precompilation, includes "wx/wx.h".
#include <wx/wxprec.h>

// for all others, include the necessary headers (this file is usually all you
// need because it includes almost all "standard" wxWidgets headers)
#ifndef WX_PRECOMP
    #include <wx/wx.h>
#endif

#include <cstdint>

#include "Common/defs.h"
#include "ControlPanel/Panel.h"
#include "RenderWindow.h"
#include "MainFrame.h"


// clang-format off
BEGIN_EVENT_TABLE( MainFrame, wxFrame )
    EVT_CLOSE( MainFrame::onClose )
    EVT_ACTIVATE( MainFrame::onActivate )
    EVT_ICONIZE( MainFrame::onIconize )
    EVT_MOVE( MainFrame::onMove )
#if wxCHECK_VERSION( 3, 1, 3 )
    EVT_DPI_CHANGED( MainFrame::onDpiChanged )
#endif
    EVT_COMMAND( wxID_ANY, wxEVT_CURRENT_SCORE_INCREASED, MainFrame::onScoreIncreased )
    EVT_COMMAND( wxID_ANY, wxEVT_ROUND_COMPLETED, MainFrame::onRoundCompleted )
    EVT_COMMAND( wxID_ANY, wxEVT_VIDEO_PLAY, MainFrame::onVideoStarted )
    EVT_COMMAND( wxID_ANY, wxEVT_VIDEO_FINISHED, MainFrame::onVideoFinished )
    EVT_COMMAND( wxID_ANY, wxEVT_WND_INITIALIZED, MainFrame::onChildWndInitialized )
    EVT_COMMAND( wxID_ANY, wxEVT_LAUNCH_PRESSED, MainFrame::onLaunchPressed )
    EVT_COMMAND( wxID_ANY, wxEVT_LAUNCH_CLICKED, MainFrame::onLaunchClicked )
    EVT_COMMAND( wxID_ANY, wxEVT_NEW_ROUND_STARTED, MainFrame::onRoundStarted )
    EVT_COMMAND( wxID_ANY, wxEVT_BALL_LOST, MainFrame::onBallLost )
    EVT_COMMAND( wxID_ANY, wxEVT_RESET, MainFrame::onReset )
END_EVENT_TABLE()
// clang-format on

MainFrame::MainFrame( wxWindow *parent, int id, const wxString &title, wxPoint pos, wxSize size, int style )
  : wxFrame( parent, id, title, pos, size, style )
{
    init();
}

bool MainFrame::Create( wxWindow *parent, int id, const wxString &title, wxPoint pos, wxSize size, int style, const wxString &name )
{
    bool returnVal = wxFrame::Create( parent, id, title, pos, size, style, name );
    if ( returnVal )
    {
        init();
        CentreOnScreen();
    }

    return returnVal;
}

void MainFrame::init()
{
#if defined( wxUSE_LOGWINDOW ) && wxUSE_LOGWINDOW && defined( USE_LOGGER ) && USE_LOGGER == 1
    wxLogWindow::SetVerbose( true );
    // wxLogWindow inherits wxLogChain, whose ctor registers itself as active target and restores the previous one on destruction.
    m_logWindow = std::make_unique<wxLogWindow>( this, wxT( "Log" ), true, false );
#endif

    SetBackgroundColour( *wxBLACK );

    wxInitAllImageHandlers();
    
    const auto &size = GetSize();

    m_renderSurface = new RenderWindow( this, wxID_ANY, nullptr, wxSize( 800, size.y ), wxBORDER_NONE | wxWANTS_CHARS );
    // panel.png is 208 px wide: fixed width (proportion 0), the chamber takes the rest.
    m_controlPanel = new ControlPanel::Panel( this, wxID_ANY, wxPoint( 800, 0 ), wxSize( 208, size.y ) );
    m_controlPanel->SetMinSize( wxSize( 208, -1 ) );

    auto *hSizer = new wxBoxSizer( wxHORIZONTAL );
    hSizer->Add( m_renderSurface, wxSizerFlags( 1 ).Expand().Border( wxALL, 0 ) );
    hSizer->Add( m_controlPanel, wxSizerFlags( 0 ).Expand().Border( wxALL, 0 ) );

    hSizer->SetMinSize( size );
    hSizer->SetSizeHints( this );

    SetSizer( hSizer );
}

void MainFrame::start()
{
    if ( !m_renderSurface || !m_controlPanel )
        return;

    m_controlPanel->Show();
    m_renderSurface->syncScoreTelemetry( m_controlPanel->currentScore(), m_controlPanel->hiScore(), false );

    m_renderSurface->start();
    m_isRunning = true;

    m_renderSurface->Raise();
    m_renderSurface->SetFocus();

    Layout();
}

void MainFrame::onVideoStarted( wxCommandEvent& )
{
    if ( !m_renderSurface || !m_controlPanel )
        return;

    m_renderSurface->init();
    m_renderSurface->loadLevel( m_controlPanel->increaseLevel() );
}

void MainFrame::onVideoFinished( wxCommandEvent& )
{
    start();
}

void MainFrame::stop()
{
    m_isRunning = false;
    if ( m_renderSurface )
        m_renderSurface->stop();
}

void MainFrame::onClose( wxCloseEvent &event )
{
    stop();
    event.Skip();
}

bool MainFrame::canForwardToRenderSurface() const
{
    return m_renderSurface && !IsBeingDeleted() && !m_renderSurface->IsBeingDeleted();
}

// EVT_ACTIVATE / EVT_ICONIZE / EVT_MOVE reach the top-level frame only: forward them to the
// render surface, which owns the chamber handle lock and the auto-pause on deactivation.
void MainFrame::onActivate( wxActivateEvent &event )
{
    if ( canForwardToRenderSurface() )
    {
        if ( event.GetActive() )
        {
            if ( m_renderSurface->IsShownOnScreen() )
                m_renderSurface->SetFocus();
            m_renderSurface->onHostActivated();
        }
        else
        {
            m_renderSurface->onHostDeactivated();
        }
    }
    event.Skip();
}

void MainFrame::onAppDeactivated()
{
    if ( canForwardToRenderSurface() )
        m_renderSurface->onHostDeactivated();
}

void MainFrame::onIconize( wxIconizeEvent &event )
{
    if ( canForwardToRenderSurface() )
        m_renderSurface->onHostIconized( event.IsIconized() );
    event.Skip();
}

void MainFrame::onMove( wxMoveEvent &event )
{
    if ( canForwardToRenderSurface() )
        m_renderSurface->onHostMoved();
    event.Skip();
}

#if wxCHECK_VERSION( 3, 1, 3 )
void MainFrame::onDpiChanged( wxDPIChangedEvent &event )
{
    if ( canForwardToRenderSurface() )
        m_renderSurface->onHostMoved();
    event.Skip();
}
#endif

void MainFrame::onScoreIncreased( wxCommandEvent& event )
{
    const int rawDelta = event.GetInt();
    const uint32_t delta = rawDelta > 0 ? static_cast<uint32_t>( rawDelta ) : 1u;
    if ( !m_controlPanel )
        return;
    const bool newRecord = m_controlPanel->addScore( delta );
    if ( m_renderSurface )
        m_renderSurface->syncScoreTelemetry( m_controlPanel->currentScore(), m_controlPanel->hiScore(), newRecord );
}

void MainFrame::onChildWndInitialized( wxCommandEvent& )
{
    if ( !m_renderSurface )
        return;

    m_renderSurface->SetFocus();
    m_renderSurface->playIntro();
}

void MainFrame::onLaunchPressed( wxCommandEvent& )
{
    if ( m_controlPanel )
        m_controlPanel->paintLaunched();
}

void MainFrame::onLaunchClicked( wxCommandEvent& )
{
    if ( m_renderSurface )
    {
        m_renderSurface->triggerLaunch();
        m_renderSurface->SetFocus();
    }
}

void MainFrame::onRoundStarted( wxCommandEvent& )
{
    if ( m_controlPanel )
        m_controlPanel->activate();
}

// Load next level
void MainFrame::onRoundCompleted( wxCommandEvent& )
{
    if ( !m_renderSurface || !m_controlPanel )
        return;
    m_renderSurface->loadLevel( m_controlPanel->increaseLevel() );
}

void MainFrame::resetToFirstLevel( bool resetStage )
{
    if ( !m_renderSurface || !m_controlPanel )
        return;
    m_controlPanel->reset();
    if ( resetStage )
        m_renderSurface->resetStage();
    m_renderSurface->resetBallSpeed();
    m_renderSurface->syncScoreTelemetry( m_controlPanel->currentScore(), m_controlPanel->hiScore(), false );
    m_renderSurface->loadLevel( m_controlPanel->increaseLevel() );
}

void MainFrame::onBallLost( wxCommandEvent& )
{
    if ( !m_renderSurface || !m_controlPanel )
        return;
    if ( m_controlPanel->decreaseLives() > 0 )
    {
        // Same level, same fortress: destroyed bricks and damaged armor stay as they are.
        m_renderSurface->retryCurrentRound();
    }
    else
    {
        // Game Over: full reset back to Stage 1 (m_stage = 0)
        resetToFirstLevel( true );
    }
}

void MainFrame::onReset( wxCommandEvent& )
{
    // Stage progression (Stage 1 -> Stage 2 -> ...): preserve m_stage
    resetToFirstLevel( false );
}
