#pragma once

// froward declarations
class MainFrame;

class App : public wxApp
{
    public:
        App();
        bool OnInit() wxOVERRIDE;

        // 3rd, and final, level exception handling: whenever an unhandled
        // exception is caught, this function is called
        bool OnExceptionInMainLoop() wxOVERRIDE;

        // Command-line flags (parsed once in OnInit, in any order):
        //   --version / -v, --robot, --no-biocore, --biocore-brain <path>
        bool isRobotRequested() const noexcept { return m_robotRequested; }
        bool isBioCoreDisabled() const noexcept { return m_noBioCore; }
        const wxString& bioCoreBrainPath() const noexcept { return m_bioCoreBrainPath; }

    private:
        void onActivateApp( wxActivateEvent& event );

        MainFrame* m_mainFrame { nullptr };
        bool m_robotRequested { false };
        bool m_noBioCore { false };
        wxString m_bioCoreBrainPath;
};

wxDECLARE_APP( App );
