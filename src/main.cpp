// For compilers that support precompilation, includes "wx/wx.h".
#include <wx/wxprec.h>

// for all others, include the necessary headers (this file is usually all you
// need because it includes almost all "standard" wxWidgets headers)
#ifndef WX_PRECOMP
    #include <wx/wx.h>
#endif

#if !wxUSE_EXCEPTIONS
    #error "This programm only works with wxUSE_EXCEPTIONS == 1"
#endif // !wxUSE_EXCEPTIONS

#if !wxUSE_GLCANVAS
    #error "OpenGL required: set wxUSE_GLCANVAS to 1 and rebuild the library"
#endif

#if defined( __LINUX__ )
    #include <X11/Xlib.h> 
#endif

#include <iostream>
#include <memory>

#include "App.h"
#include "Common/Version.h"
#include "MainFrame.h"

#include "resources/sample.xpm"

#if !defined( WXFORTRESS_TESTING )
wxIMPLEMENT_APP( App );
#else
wxIMPLEMENT_APP_NO_MAIN( App );
#endif

App::App()
{
#if defined( __LINUX__ )
    XInitThreads();
#endif
}

bool App::OnInit()
{
    for ( int i = 1; i < argc; ++i )
    {
        const wxString arg = argv[ i ];
        if ( arg == "--version" || arg == "-v" )
        {
            std::cout << "wxFortress " << WXFORTRESS_VERSION_STRING << std::endl;
            return false;
        }
        if ( arg == "--robot" )
        {
            m_robotRequested = true;
        }
        else if ( arg == "--no-biocore" )
        {
            m_noBioCore = true;
        }
        else if ( arg == "--bio-levels" )
        {
            m_levelMode = LevelMode::BioAlways;
        }
        else if ( arg == "--classic-levels" )
        {
            m_levelMode = LevelMode::ClassicAlways;
        }
        else if ( arg == "--biocore-brain" )
        {
            if ( i + 1 < argc )
                m_bioCoreBrainPath = argv[ ++i ];
            else
                std::cerr << "wxFortress: --biocore-brain requires a path" << std::endl;
        }
    }

    Bind( wxEVT_ACTIVATE_APP, &App::onActivateApp, this );

    try
    {
        m_mainFrame = new MainFrame(); // will delete by wxApp at exit as top level window
        const wxString windowTitle = wxString::Format( "wxFortress %s", WXFORTRESS_VERSION_STRING );
        if ( m_mainFrame->Create( nullptr, wxID_ANY, windowTitle ) )
        {
            // Give it an icon
            m_mainFrame->SetIcon( sample_xpm );
            m_mainFrame->Show();

            return true;
        }
        // Create() failed before the frame became a top-level window: nothing else owns it.
        if ( m_mainFrame && !wxTopLevelWindows.Find( m_mainFrame ) )
            delete m_mainFrame;
        m_mainFrame = nullptr;
    }
    catch ( const std::exception& e )
    {
        // A frame already registered as a top-level window is destroyed by wxWidgets itself.
        if ( m_mainFrame && !wxTopLevelWindows.Find( m_mainFrame ) )
            delete m_mainFrame;
        m_mainFrame = nullptr;
        wxMessageBox( e.what(), "Exception Caught", wxOK );
    }
  
    // Something went wrong ...
    return false;
}

// Alt+Tab / switching to another application: release the chamber handle and pause active play.
void App::onActivateApp( wxActivateEvent& event )
{
    if ( !event.GetActive() && m_mainFrame && wxTopLevelWindows.Find( m_mainFrame ) && !m_mainFrame->IsBeingDeleted() )
        m_mainFrame->onAppDeactivated();
    event.Skip();
}

bool App::OnExceptionInMainLoop()
{
    try 
    { 
        throw; 
    }
    catch ( const std::exception& e )
    {
        if ( m_mainFrame && wxTopLevelWindows.Find( m_mainFrame ) && !m_mainFrame->IsBeingDeleted() )
            m_mainFrame->stop();
        wxMessageBox( e.what(), "Exception Caught", wxOK );
    }
    return false;
}

