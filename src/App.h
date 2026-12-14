#pragma once

#include <cstdint>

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

        // Fortress source: Bio-AI Level Architect from Stage 2 on (default), on every stage
        // (--bio-levels) or never (--classic-levels). BioCore off or faulted always means classic.
        enum class LevelMode : uint8_t
        {
            AdaptiveStage2Plus = 0,
            BioAlways = 1,
            ClassicAlways = 2,
        };

        // Command-line flags (parsed once in OnInit, in any order; the last level flag wins):
        //   --version / -v, --robot, --no-biocore, --biocore-brain <path>, --bio-levels,
        //   --classic-levels
        bool isRobotRequested() const noexcept { return m_robotRequested; }
        bool isBioCoreDisabled() const noexcept { return m_noBioCore; }
        const wxString& bioCoreBrainPath() const noexcept { return m_bioCoreBrainPath; }
        LevelMode levelMode() const noexcept { return m_levelMode; }

    private:
        void onActivateApp( wxActivateEvent& event );

        MainFrame* m_mainFrame { nullptr };
        bool m_robotRequested { false };
        bool m_noBioCore { false };
        wxString m_bioCoreBrainPath;
        LevelMode m_levelMode { LevelMode::AdaptiveStage2Plus };
};

wxDECLARE_APP( App );
