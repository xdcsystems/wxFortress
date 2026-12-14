#pragma once

#include <cstdint>
#include <memory>

#include <wx/timer.h>

#include "Counter.hpp"

DECLARE_LOCAL_EVENT_TYPE( wxEVT_LAUNCH_CLICKED, -1 )

namespace ControlPanel
{
    class Panel final : public wxWindow
    {
        private:
            using bitmapPtr = std::shared_ptr<wxBitmap>;
            using memoryDCPtr = std::shared_ptr<wxMemoryDC>;

        public:
            Panel(
                wxWindow* parent,
                wxWindowID id,
                const wxPoint& pos = wxDefaultPosition,
                const wxSize& size = wxDefaultSize,
                long style = wxBORDER_NONE,
                const wxString& name = wxASCII_STR( wxPanelNameStr ) );
            ~Panel() override;

            bool AcceptsFocus() const override { return false; }
            bool AcceptsFocusFromKeyboard() const override { return false; }

            void paintLaunched();
            void activate();
            void reset();
            bool addScore( uint32_t delta );
            void increaseScore();
            unsigned char decreaseLives();
            unsigned short increaseLevel();
            unsigned short currentLevel() const;
            uint32_t currentScore() const { return m_score.value(); }
            uint32_t hiScore() const { return m_hiScore.value(); }

        private:
            // Event Handlers
            void onPaint( wxPaintEvent& );
            void onLeftDown( wxMouseEvent& );
            void onMouseMove( wxMouseEvent& );
            void onRepaintTimer( wxTimerEvent& );
            bool isPointInLaunchButton( const wxPoint& pt ) const;
            bool m_hoverLaunch { false };
            bool m_isLaunched { false };

            // Helper functions
            void init();
            void render( wxDC& dc, const bitmapPtr& panel );
            void refreshDisplayValue( const Counter& counter );
            void flushDirtyCounters();
            void cancelDirtyCounters();
            void loadHiScore();
            void saveHiScoreIfDirty();

            // Private data
            // Bitmaps are declared before the memory DCs, so the DCs (which may still select them)
            // are destroyed first.
            bitmapPtr m_bitmapPanelBuffer;
            bitmapPtr m_bitmapPanelLaunchedBuffer;
            bitmapPtr m_bitmapControlBgBuffer;
            bitmapPtr m_numbers;

            memoryDCPtr m_mdc;
            memoryDCPtr m_numbersDC;

            // Score repaint coalescing: a 3x3 chain detonation queues up to 9+ score events per tick;
            // the counters are repainted at most once per ~85 ms instead of a GDI blit per brick.
            wxTimer m_repaintTimer;
            bool m_scoreDirty { false };
            bool m_hiScoreDirtyPaint { false };

            Counter m_hiScore { 67, 181 };
            Counter m_score { 67, 267 };
            Counter m_lives { 67, 353 };
            Counter m_level { 67, 439 };

            uint32_t m_runStartHiScore { 0 };
            bool m_hiScoreDirty { false };
            bool m_newRecordNotified { false };

            wxDECLARE_EVENT_TABLE();
    };
}
