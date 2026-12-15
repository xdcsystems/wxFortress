#pragma once

#include "Common/NonCopyable.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <glm/mat4x4.hpp>

#include "App.h"
#include "AiProtocols.hpp"
#include "BioCuratorBridge.hpp"
#include "StageDirector.hpp"
#include "BallPhysics.hpp"
#include "Resonance.hpp"
#include "Sounds/SfxQueue.hpp"


// Forward declarations
class SpriteRenderer;
class Texture2D;

namespace Shapes
{
    class ParticleGenerator;
    class Ball;
    class Board;
    class Bricks;
    class Explosions;

    enum class State : unsigned char
    {
        RUN,
        PAUSED,
        STOPPED,
    };

    class ShapesManager final : private NonCopyable
    {
        using rendererPtr = std::shared_ptr<SpriteRenderer>;
        using particlesPtr = std::shared_ptr<ParticleGenerator>;

        public:
            ShapesManager( wxWindow* parent, const rendererPtr& spriteRenderer );
            ~ShapesManager() = default;


            void run( bool bNewRound = false );
            void pause() { m_state = State::PAUSED; m_smoothedPaddleVelX = 0.0f; m_paddleVelPeak.reset(); clearPaddleKeys(); }
            void stop();

            bool isRunning() const { return m_state == State::RUN; }
            bool isPaused() const { return m_state == State::PAUSED; }
            bool isStopped() const { return m_state == State::STOPPED; }

            bool isRobotMode() const noexcept { return m_isRobot; }
            bool toggleRobotMode() noexcept;

            unsigned int resonanceMultiplier() const noexcept { return m_resonance.multiplier(); }
            float resonanceMusicDuckScale() const noexcept
            {
                return Resonance::musicDuckScaleForMultiplier( m_resonance.multiplier() );
            }
            bool consumePendingImpact( bool& outMaxOrFinal ) noexcept;
            // Round-clear facts for the HIGH-SPEED CAPTURE gate: chain blast / direct RED finish,
            // resonance and active orbs (the caller adds the new record flag and the level breaches).
            bool consumeRoundFinishTelemetry( StageDirector::HighSpeedCaptureContext& outContext ) noexcept;

            std::string activeProtocolHudText() const { return m_protocols.hudStatusText( hasMagLockedBalls() ); }
            bool hasMagLockedBalls() const noexcept;
            bool releaseMagLockedBalls() noexcept;
            void setStageIncidents( unsigned int incidents ) noexcept { m_stageIncidents = incidents; }

            // BioCore Curator: latest advice (inactive advice = exact pre-Curator behaviour) and the
            // observation snapshot (recordGapNorm is filled in by the caller, flags are events).
            void setCuratorAdvice( const BioCurator::CuratorAdvice& advice ) noexcept { m_curatorAdvice = advice; }
            const BioCurator::CuratorAdvice& curatorAdvice() const noexcept { return m_curatorAdvice; }
            BioCurator::InputSnapshot curatorSnapshot() const noexcept;
            void notifyBreach() noexcept { m_curatorBreachImpulse = 1.0f; }

            void update( double deltaTimeSec, int remainingSteps = 1 );
            // Gameplay SFX raised by update() (brick, paddle, wall, armor, Mag-Lock auto-release),
            // handed to sink( const SfxQueue::Event& ) in FIFO order. The caller drains right after
            // the fixed steps, before the frame is presented: no wx event round trip, no extra frame.
            template <class Sink>
            std::size_t drainPendingSfx( Sink&& sink ) { return m_sfxQueue.drain( std::forward<Sink>( sink ) ); }
            void clearPendingSfx() noexcept { m_sfxQueue.clear(); }
            std::size_t pendingSfxCount() const noexcept { return m_sfxQueue.size(); }
            void setPaddleMouseX( float mouseX );
            // Authoritative paddle box (never the visual recoil offset) and logical arena size, both in
            // bottom-up arena space: read by the chamber handle lock to pin the cursor rail.
            Physics::Aabb paddleBounds() const noexcept;
            Physics::Vec2 arenaSize() const noexcept { return { m_arenaCfg.width, m_arenaCfg.height }; }
            // Arrow key state fed from key events (avoids a per-tick wxGetKeyState() X11 round trip).
            void setPaddleKeyLeft( bool held ) noexcept { m_keyLeftHeld = held; }
            void setPaddleKeyRight( bool held ) noexcept { m_keyRightHeld = held; }
            void clearPaddleKeys() noexcept { m_keyLeftHeld = false; m_keyRightHeld = false; }
            void setRenderAlpha( float alpha );
            void syncPreviousState();
            void renderFrame();

            void resize( const wxSize& size, const glm::mat4& projection );
            // Classic levels.txt map or a Bio-AI Level Architect fortress (see levelMode()). A retry of
            // the same (level, stage) after a lost life replays the cached fortress.
            void loadLevel( unsigned short level, unsigned short stage = 0 );
            // Same-level retry after a lost life: keeps the surviving bricks and their HP, resets the
            // orbs / protocols / capsules and cools the speed to the stage launch floor. Returns
            // false when no live brick is left (the caller must not wait for a launch then).
            bool resetForRetry();
            void resetBallSpeed();

            // Bio-AI Level Architect switches (read from App at construction; setters for tests).
            void setLevelMode( App::LevelMode mode ) noexcept { m_levelMode = mode; }
            App::LevelMode levelMode() const noexcept { return m_levelMode; }
            void setBioCoreEnabled( bool enabled ) noexcept { m_bioCoreEnabled = enabled; }
            bool isBioCoreEnabled() const noexcept { return m_bioCoreEnabled; }

        protected:
            struct BallInstance
            {
                Physics::BallState state {};
                Physics::Vec2 prevCenter { 0.0f, 0.0f };
                Physics::Vec2 magLaunchVel { 0.0f, 0.0f };
                bool magLocked { false };
                float magOffsetX { 0.0f };
                float robotHoldSec { 0.0f };
                float baseSpeed { 0.0f }; // canonical speed (no LimiterOff boost, no Bio-AI scale)
            };

            // Helper functions
            void initBallVelocity();
            void resetRoundTransients() noexcept;
            void dropDryBounceCapsule();
            void stepOrbPlasma( float dtSec, bool emitWake );
            void updatePaddleInput( float dtSec, int remainingSteps = 1 );
            Physics::Aabb updateBallPosition( const Physics::Aabb& boardBounds, bool syncPrev = false );
            void activateProtocol( AiProtocols::ProtocolKind kind );
            void syncPhysBricksFromBricks();
            float targetBioSpeedScale() const noexcept;
            void applyBallEffectiveSpeed( BallInstance& b ) noexcept;
            StageDirector::StageProfile curatorStageProfile() const noexcept;
            void stepCuratorCounters( float dtSec, unsigned int bricksDestroyed ) noexcept;

        private:
            // Private data
            wxSize m_size;
            State m_state { State::STOPPED };

            bool m_isRobot { false };
            unsigned int m_robotDryBounces { 0 };
            bool m_dryBounceCapsuleDropped { false }; // one stall capsule per dry streak
            unsigned short m_stage { 0 };
            unsigned int m_stageIncidents { 0 };
            float m_currentBallSpeed { 0.0f };
            bool m_isRoundCompleted { false };
            bool m_hasMouseTarget { false };
            float m_mouseTargetX { 0.0f };
            bool m_keyLeftHeld { false };
            bool m_keyRightHeld { false };

            Resonance::State m_resonance {};
            Resonance::PaddleRecoil m_paddleRecoil {};
            AiProtocols::ActiveState m_protocols {};
            std::vector<AiProtocols::ProtocolCapsule> m_capsules;
            float m_smoothedPaddleVelX { 0.0f };
            Physics::PaddleVelPeakWindow m_paddleVelPeak {}; // 60 ms Skill Shot peak window
            float m_paddleSkillFlashSec { 0.0f };
            bool m_pendingImpact { false };
            bool m_pendingImpactMaxOrFinal { false };
            bool m_pendingHighSpeedCapture { false };
            bool m_pendingHighSpeedChainBlast { false };
            bool m_pendingHighSpeedReactiveRed { false };
            unsigned int m_pendingHighSpeedBallCount { 1u };
            unsigned int m_pendingHighSpeedResonance { 1u };
            bool m_plasmaPeakAnnounced { false };
            unsigned int m_roundSkillShots { 0u };
            bool m_vectorCutAnnounced { false };

            BioCurator::CuratorAdvice m_curatorAdvice {};
            App::LevelMode m_levelMode { App::LevelMode::AdaptiveStage2Plus };
            bool m_bioCoreEnabled { false };
            bool m_hasCachedBioGrid { false };
            unsigned short m_cachedBioLevel { 0 };
            unsigned short m_cachedBioStage { 0 };
            std::vector<std::vector<int>> m_cachedBioGrid;
            float m_curatorBrickRate { 0.0f };       // EMA of bricks destroyed per second
            float m_curatorSkillShotImpulse { 0.0f }; // 1 on a Skill Shot, decays over ~2 s
            float m_curatorBreachImpulse { 0.0f };    // 1 on a breach, decays over ~3 s of play
            float m_appliedBioSpeedScale { 1.0f };    // Bio-AI flow scale, stepped on paddle contacts only

            Physics::ArenaConfig m_arenaCfg {};
            std::vector<BallInstance> m_balls;
            Physics::PaddleState m_paddleState {};
            float m_prevPaddleX { 0.0f };
            float m_renderAlpha { 1.0f };
            float m_particleSpawnAccum { 0.0f };
            std::vector<Physics::BallState> m_robotBallScratch;
            std::vector<Physics::BrickItem> m_physBricks;
            bool m_physBricksDirty { true };     // m_physBricks must be rebuilt from m_bricks
            std::vector<uint8_t> m_lostFlags;    // per-tick scratch, reused to avoid allocations
            SfxQueue::Queue m_sfxQueue {};       // fixed-capacity, allocation-free SFX trigger FIFO

            wxEvtHandler* m_eventHandler { nullptr };

            std::shared_ptr<Ball> m_ball;
            std::shared_ptr<Board> m_board;
            std::shared_ptr<Bricks> m_bricks;
            std::shared_ptr<Explosions> m_explosions;
            std::shared_ptr<Texture2D> m_capsuleSprite;

            particlesPtr m_particles;
            rendererPtr m_renderer;
    };
}
