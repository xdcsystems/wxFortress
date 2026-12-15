// For compilers that support precompilation, includes "wx/wx.h".
#include <wx/wxprec.h>

// for all others, include the necessary headers (this file is usually all you
// need because it includes almost all "standard" wxWidgets headers)
#ifndef WX_PRECOMP
    #include <wx/wx.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <vector>

#include <glm/common.hpp>
#include <glm/trigonometric.hpp>

#include "App.h"
#include "Common/defs.h"
#include "Common/ScopeExit.hpp"
#include "Base.h"
#include "Ball.h"
#include "Brick.h"
#include "BrickMechanics.hpp"
#include "Bricks.h"
#include "Board.h"
#include "Explosions.h"
#include "LevelArchitect.hpp"
#include "ParticleGenerator.h"
#include "Renderer/ResourceManager.h"
#include "Renderer/SpriteRenderer.h"
#include "Renderer/Texture.h"
#include "RobotTactics.hpp"
#include "ShapesManager.h"

DEFINE_LOCAL_EVENT_TYPE( wxEVT_CURRENT_SCORE_INCREASED )
DEFINE_LOCAL_EVENT_TYPE( wxEVT_ROUND_COMPLETED )
DEFINE_LOCAL_EVENT_TYPE( wxEVT_BALL_LOST )
DEFINE_LOCAL_EVENT_TYPE( wxEVT_PROTOCOL_ACTIVATED )
DEFINE_LOCAL_EVENT_TYPE( wxEVT_TELEMETRY_SIGNAL )

using namespace Shapes;

namespace
{
    // Mag-Lock auto-release keeps its historical cue: the soft paddle Pong at pitch 1.18.
    constexpr float kMagAutoReleasePitch = 1.18f;

    // Stage 1 launch speed (canonical baseSpeed floor; stages add StageProfile::startSpeedBonusPx).
    // Snappier than the legacy 3 px / 16 ms = 187.5 px/s serve, well under kCanonicalMaxSpeed.
    constexpr float kInitialBallSpeedPxPerSec = 245.0f;
    static_assert( kInitialBallSpeedPxPerSec < Physics::kCanonicalMaxSpeed, "launch speed must stay below the canonical cap" );

    // BioCore Curator observation counters and hint gates.
    constexpr float kCuratorBrickRateTauSec = 2.0f;
    constexpr float kCuratorSkillShotDecaySec = static_cast<float>( BioCurator::kSkillShotImpulseDecaySec );
    constexpr float kCuratorBreachDecaySec = static_cast<float>( BioCurator::kBreachImpulseDecaySec );
    constexpr float kCuratorDryBounceNorm = 5.0f;
}

ShapesManager::ShapesManager( wxWindow* parent, const rendererPtr& spriteRenderer )
    : m_eventHandler( parent->GetEventHandler() )
    , m_renderer( spriteRenderer )
{
    m_currentBallSpeed = kInitialBallSpeedPxPerSec;
    m_ball = std::make_shared<Ball>();
    m_board = std::make_shared<Board>();
    m_bricks = std::make_shared<Bricks>();
    m_explosions = std::make_shared<Explosions>();
    m_capsuleSprite = ResourceManager::LoadTexture(
        "resources/images/ProtocolCapsule.png",
        "protocol_capsule" );

    // set render-specific controls (640 slots cover 3 high-speed plasma orbs + concurrent bursts)
    m_particles = std::make_shared<ParticleGenerator>( 640 );

    BallInstance primary {};
    primary.state.radius = m_ball->radius();
    m_balls.push_back( primary );
    // Capsule drops (YELLOW containers, dry-bounce stall) never allocate in the 120 Hz step loop.
    m_capsules.reserve( AiProtocols::kMaxActiveCapsules );

    // CLI flags are parsed once in App::OnInit() (any position: --no-biocore --robot works).
    if ( wxTheApp )
    {
        m_isRobot = wxGetApp().isRobotRequested();
        m_levelMode = wxGetApp().levelMode();
        m_bioCoreEnabled = !wxGetApp().isBioCoreDisabled() && BioCurator::BioCuratorBridge::isAvailable();
    }
}

// Bio-AI flow scale the advice asks for (exactly 1 while the Curator is inactive).
float ShapesManager::targetBioSpeedScale() const noexcept
{
    return m_curatorAdvice.active ? Physics::sanitizeBioSpeedScale( m_curatorAdvice.ballSpeedScale ) : 1.0f;
}

// Derives the flying speed forward from the canonical baseSpeed (LimiterOff boost, then the
// applied Bio-AI scale) and rescales the live (or Mag-Lock launch) velocity, keeping direction.
void ShapesManager::applyBallEffectiveSpeed( BallInstance& b ) noexcept
{
    if ( !( b.baseSpeed > 0.0f ) || !std::isfinite( b.baseSpeed ) )
        b.baseSpeed = Physics::clampCanonicalBaseSpeed( m_currentBallSpeed, m_arenaCfg.minSpeed );
    const float eff = Physics::effectiveBallSpeed(
        b.baseSpeed,
        m_protocols.isLimiterActive(),
        m_appliedBioSpeedScale,
        m_arenaCfg.minSpeed,
        m_arenaCfg.maxSpeed,
        AiProtocols::kLimiterMaxSpeed,
        Physics::bioDampFloorSpeed( b.baseSpeed ) );
    Physics::Vec2& v = b.magLocked ? b.magLaunchVel : b.state.vel;
    v = Physics::normalizeSafe( v, { 0.35f, 0.93f } ) * eff;
}

StageDirector::StageProfile ShapesManager::curatorStageProfile() const noexcept
{
    return StageDirector::profileForStage( m_stage, m_curatorAdvice.active ? m_curatorAdvice.stagePressureBias : 0.0f );
}

void ShapesManager::stepCuratorCounters( float dtSec, unsigned int bricksDestroyed ) noexcept
{
    if ( !( dtSec > 0.0f ) )
        return;
    const float keep = std::exp( -dtSec / kCuratorBrickRateTauSec );
    m_curatorBrickRate = m_curatorBrickRate * keep + static_cast<float>( bricksDestroyed ) / kCuratorBrickRateTauSec;
    m_curatorSkillShotImpulse = ( std::max )( 0.0f, m_curatorSkillShotImpulse - dtSec / kCuratorSkillShotDecaySec );
    m_curatorBreachImpulse = ( std::max )( 0.0f, m_curatorBreachImpulse - dtSec / kCuratorBreachDecaySec );
}

BioCurator::InputSnapshot ShapesManager::curatorSnapshot() const noexcept
{
    BioCurator::InputSnapshot in {};
    in.brickBreakRate = static_cast<double>( m_curatorBrickRate );
    const unsigned int mult = m_resonance.multiplier();
    in.resonanceNorm = ( Resonance::kMaxMultiplier > 1u && mult > 1u )
        ? static_cast<double>( mult - 1u ) / static_cast<double>( Resonance::kMaxMultiplier - 1u )
        : 0.0;
    in.dryBouncePressure =
        std::clamp( static_cast<double>( m_robotDryBounces ) / static_cast<double>( kCuratorDryBounceNorm ), 0.0, 1.0 );
    in.breachImpulse = static_cast<double>( m_curatorBreachImpulse );
    in.skillShotImpulse = static_cast<double>( m_curatorSkillShotImpulse );
    in.stageIndex = m_stage;
    return in;
}

void ShapesManager::loadLevel( unsigned short level, unsigned short stage )
{
    m_sfxQueue.clear();
    m_physBricksDirty = true;
    m_stage = stage;
    resetRoundTransients();

    // Progressive Stage 1 -> N escalation with bounded tension sawtooth ceiling
    const StageDirector::StageProfile stageProfile = StageDirector::profileForStage( m_stage );
    const float stageFloor = kInitialBallSpeedPxPerSec + stageProfile.startSpeedBonusPx;
    m_currentBallSpeed = std::clamp( m_currentBallSpeed, stageFloor, stageProfile.levelStartMaxSpeed );

    // let's throw some bricks
    constexpr unsigned short kLevelsPerStage = 5u;
    if ( level == 0u || level > kLevelsPerStage )
    {
        // Past the last level: levels.txt throws stage_complete_exception exactly as before.
        m_hasCachedBioGrid = false;
        m_bricks->loadLevel( level, stage );
        return;
    }

    // Kill switch: no BioCore (build or --no-biocore), --classic-levels, or a faulted watchdog
    // always means the classic handcrafted map.
    const bool watchdogFaulted = ( m_curatorAdvice.tier == BioCurator::WatchdogTier::Cooldown ||
                                   m_curatorAdvice.tier == BioCurator::WatchdogTier::Disabled );
    const bool bioAllowed = m_bioCoreEnabled && !watchdogFaulted;
    const bool useBioArchitect = bioAllowed &&
        ( m_levelMode == App::LevelMode::BioAlways ||
          ( m_levelMode == App::LevelMode::AdaptiveStage2Plus && stage >= 1u && m_curatorAdvice.active ) );

    if ( !useBioArchitect )
    {
        m_hasCachedBioGrid = false;
        m_bricks->loadLevel( level, stage );
        return;
    }

    // A retry of the same (level, stage) after a lost life replays the same fortress.
    if ( !m_hasCachedBioGrid || m_cachedBioStage != stage || m_cachedBioLevel != level )
    {
        const BioCurator::LevelGenome genome = m_curatorAdvice.active ? m_curatorAdvice.levelGenome : BioCurator::LevelGenome {};
        m_cachedBioGrid = LevelArchitect::generate( level, stage, genome ).grid;
        m_cachedBioLevel = level;
        m_cachedBioStage = stage;
        m_hasCachedBioGrid = true;
    }
    m_bricks->loadGrid( m_cachedBioGrid, stage );
}

void ShapesManager::resetRoundTransients() noexcept
{
    m_resonance.reset();
    m_paddleRecoil.reset();
    m_protocols.reset();
    m_capsules.clear();
    m_smoothedPaddleVelX = 0.0f;
    m_paddleSkillFlashSec = 0.0f;
    m_pendingImpact = false;
    m_pendingImpactMaxOrFinal = false;
    m_pendingHighSpeedCapture = false;
    m_pendingHighSpeedChainBlast = false;
    m_pendingHighSpeedResonance = 1u;
    m_plasmaPeakAnnounced = false;
    m_roundSkillShots = 0u;
    m_vectorCutAnnounced = false;
    m_pendingHighSpeedReactiveRed = false;
    m_pendingHighSpeedBallCount = 1u;
    m_paddleVelPeak.reset();
    m_robotDryBounces = 0u;
    m_dryBounceCapsuleDropped = false;
}

bool ShapesManager::resetForRetry()
{
    // Same fortress: the surviving bricks keep their positions and remaining HP (no map reload).
    m_sfxQueue.clear();
    m_physBricksDirty = true;
    m_isRoundCompleted = false;
    stop();

    // Cool down to the stage launch floor; the Bio-AI scale is re-synced at launch.
    m_currentBallSpeed = Physics::clampCanonicalBaseSpeed(
        StageDirector::retryLaunchSpeed( kInitialBallSpeedPxPerSec, m_stage ), m_arenaCfg.minSpeed );

    // A single orb resting on the paddle, served again by the launch countdown.
    if ( m_board )
        updateBallPosition( m_board->bounds(), true );

    std::size_t aliveBricks = 0u;
    for ( const auto& brick : m_bricks->items() )
        aliveBricks += brick->isAlive() ? 1u : 0u;
    return StageDirector::retryCanResume( aliveBricks );
}

void ShapesManager::resetBallSpeed()
{
    m_currentBallSpeed = kInitialBallSpeedPxPerSec;
    m_appliedBioSpeedScale = 1.0f;
    m_curatorBreachImpulse = 0.0f;
    m_curatorSkillShotImpulse = 0.0f;
    m_curatorBrickRate = 0.0f;
    m_sfxQueue.clear();
    // Game Over / full reset: the next fortress is generated afresh.
    m_hasCachedBioGrid = false;
}

bool ShapesManager::toggleRobotMode() noexcept
{
    m_isRobot = !m_isRobot;
    m_robotDryBounces = 0;
    return m_isRobot;
}

bool ShapesManager::consumePendingImpact( bool& outMaxOrFinal ) noexcept
{
    if ( !m_pendingImpact )
        return false;
    outMaxOrFinal = m_pendingImpactMaxOrFinal;
    m_pendingImpact = false;
    m_pendingImpactMaxOrFinal = false;
    return true;
}

bool ShapesManager::consumeRoundFinishTelemetry( StageDirector::HighSpeedCaptureContext& outContext ) noexcept
{
    if ( !m_pendingHighSpeedCapture )
        return false;
    outContext.lastKillWasChainBlast = m_pendingHighSpeedChainBlast;
    outContext.lastKillWasReactiveRed = m_pendingHighSpeedReactiveRed;
    outContext.resonanceMultiplier = m_pendingHighSpeedResonance;
    outContext.activeBallCount = m_pendingHighSpeedBallCount;
    m_pendingHighSpeedCapture = false;
    m_pendingHighSpeedChainBlast = false;
    m_pendingHighSpeedReactiveRed = false;
    m_pendingHighSpeedResonance = 1u;
    m_pendingHighSpeedBallCount = 1u;
    return true;
}

bool ShapesManager::hasMagLockedBalls() const noexcept
{
    if ( m_isRoundCompleted )
        return false;
    for ( const auto& b : m_balls )
    {
        if ( b.magLocked )
            return true;
    }
    return false;
}

bool ShapesManager::releaseMagLockedBalls() noexcept
{
    bool released = false;
    for ( auto& b : m_balls )
    {
        if ( !b.magLocked )
            continue;
        b.magLocked = false;
        b.robotHoldSec = 0.0f;
        const float spd = std::clamp(
            Physics::length( b.magLaunchVel ),
            m_arenaCfg.minSpeed,
            m_arenaCfg.maxSpeed );
        const Physics::Vec2 dir = Physics::normalizeSafe( b.magLaunchVel, { 0.35f, 0.93f } );
        b.state.vel = Physics::detail::enforceMinVerticalSlope( dir * spd, m_arenaCfg.minAbsSinAngle );
        if ( b.state.vel.y < 0.0f )
            b.state.vel.y = -b.state.vel.y;
        released = true;
    }
    return released;
}

void ShapesManager::syncPhysBricksFromBricks()
{
    const auto& brickList = m_bricks->items();
    m_physBricks.clear();
    m_physBricks.reserve( brickList.size() );
    for ( const auto& brick : brickList )
    {
        m_physBricks.push_back( Physics::BrickItem {
            brick->bounds(),
            brick->isAlive(),
            brick->hp(),
            static_cast<unsigned char>( brick->type() )
        } );
    }
}

void ShapesManager::activateProtocol( AiProtocols::ProtocolKind kind )
{
    if ( kind == AiProtocols::ProtocolKind::None )
        return;

    // Entry edge into a risky state (sampled strictly before activation) gates the Curator voice.
    const bool enteredRisky = AiProtocols::isRiskyProtocol( kind ) && !m_protocols.isRiskyActive();

    const StageDirector::StageProfile stageProfile = curatorStageProfile();
    m_protocols.activate( kind, stageProfile.magLockDurationSec );

    if ( kind == AiProtocols::ProtocolKind::Split && !m_balls.empty() )
    {
        // Prefer an unlocked ball as split source; if all locked, use the first one.
        std::size_t srcIdx = 0u;
        for ( std::size_t i = 0u; i < m_balls.size(); ++i )
        {
            if ( !m_balls[ i ].magLocked )
            {
                srcIdx = i;
                break;
            }
        }
        const bool srcLocked = m_balls[ srcIdx ].magLocked;
        Physics::BallState srcState = m_balls[ srcIdx ].state;
        if ( srcLocked )
            srcState.vel = m_balls[ srcIdx ].magLaunchVel;

        const auto clones = AiProtocols::createSplitBalls( srcState, m_balls.size(), m_arenaCfg, AiProtocols::kMaxBalls, srcLocked );
        for ( const auto& cloneState : clones )
        {
            BallInstance inst {};
            inst.state = cloneState;
            inst.prevCenter = cloneState.center;
            inst.baseSpeed = m_balls[ srcIdx ].baseSpeed;
            m_balls.push_back( inst );
        }
    }
    else if ( kind == AiProtocols::ProtocolKind::LimiterOff )
    {
        // Forward-only: the boost is derived from each canonical baseSpeed (no saved-speed drift).
        for ( auto& b : m_balls )
            applyBallEffectiveSpeed( b );
    }

    const glm::vec3 tint = AiProtocols::capsuleTint( kind );
    m_particles->spawnBurst(
        { m_paddleState.box.center().x, m_paddleState.box.top() },
        1.0f,
        14u,
        glm::vec4( tint, 1.0f ) );

    queueCommandEvent( m_eventHandler, wxEVT_PROTOCOL_ACTIVATED, static_cast<int>( kind ), enteredRisky ? 1L : 0L );
}

void ShapesManager::dropDryBounceCapsule()
{
    m_dryBounceCapsuleDropped = true;
    const auto kind = Physics::dryBounceCapsulePrefersSplit( m_balls.size(), AiProtocols::kMaxBalls )
        ? AiProtocols::ProtocolKind::Split
        : AiProtocols::ProtocolKind::OverheatPierce;

    // Upper-centre drop point, well above the paddle: a diegetic offer, never an auto-activation.
    AiProtocols::ProtocolCapsule cap {};
    cap.kind = kind;
    cap.box = {
        0.5f * ( m_arenaCfg.width - AiProtocols::kCapsuleWidth ),
        m_arenaCfg.height * Physics::kDryBounceCapsuleDropHeightRatio,
        AiProtocols::kCapsuleWidth,
        AiProtocols::kCapsuleHeight
    };
    cap.fallSpeed = AiProtocols::kCapsuleFallSpeed * curatorStageProfile().capsuleFallScale;
    cap.active = true;
    m_capsules.push_back( cap );
    m_protocols.spawnCooldownSec = ( std::max )( m_protocols.spawnCooldownSec, AiProtocols::kCapsuleSpawnCooldownSec );

    m_particles->spawnBurst(
        cap.box.center(),
        0.0f,
        10u,
        glm::vec4( AiProtocols::capsuleTint( kind ), 1.0f ) );
}

void ShapesManager::stepOrbPlasma( float dtSec, bool emitWake )
{
    // Advance existing particles to the current step BEFORE spawning fresh sheath/wake elements
    // at the orb's current position (prevents newly spawned bow arcs from stepping ahead of the nose).
    m_particles->stepParticles( dtSec );
    if ( !m_isRoundCompleted && !m_balls.empty() )
    {
        m_particleSpawnAccum += dtSec * 120.0f;
        const unsigned int totalSteps = static_cast<unsigned int>( m_particleSpawnAccum );
        m_particleSpawnAccum -= static_cast<float>( totalSteps );
        if ( totalSteps > 0u )
        {
            const float r = m_ball->radius();
            for ( unsigned int s = 0u; s < totalSteps; ++s )
            {
                for ( const auto& orb : m_balls )
                    m_particles->spawnPlasmaOrb( orb.state.center, orb.state.vel, r, emitWake && !orb.magLocked );
            }
        }
    }
}

Physics::Aabb ShapesManager::updateBallPosition( const Physics::Aabb& boardBounds, bool syncPrev )
{
    if ( m_size.x < 1 || m_size.y < 1 )
        return {};

    // set single ball on board
    const auto ballBounds = m_ball->bounds();

    m_ball->moveTo(
        boardBounds.x + ( boardBounds.w - ballBounds.w ) / 2.0f,
        boardBounds.top() );

    m_balls.clear();
    BallInstance primary {};
    primary.state.center = m_ball->center();
    primary.state.radius = m_ball->radius();
    primary.state.vel = { 0.0f, 0.0f };
    primary.prevCenter = primary.state.center;
    m_balls.push_back( primary );

    if ( syncPrev )
        syncPreviousState();

    return m_ball->bounds();
}

void ShapesManager::resize( const wxSize& size, const glm::mat4& projection )
{
    m_size = size;
    m_arenaCfg.width = static_cast<float>( size.x );
    m_arenaCfg.height = static_cast<float>( size.y );
    m_particles->resize( projection );

    if ( m_state == State::RUN || m_state == State::PAUSED )
        return;

    // set board position
    auto boardBounds = m_board->bounds();
    m_board->moveTo( ( m_size.x - boardBounds.w ) / 2.0f, 15.0f );

    // set ball on board
    boardBounds = m_board->bounds();
    m_paddleState.box = boardBounds;
    m_paddleState.speed = 0.0f;

    updateBallPosition( boardBounds, true );
}

void ShapesManager::initBallVelocity()
{
    static thread_local std::mt19937 rng( std::random_device {}() );
    std::uniform_int_distribution<int> distAngle(
        static_cast<int>( BEGIN_ANGLE ),
        static_cast<int>( END_ANGLE ) ); // [30..150]

    int angleDeg = 90;
    do
    {
        angleDeg = distAngle( rng );
    } while ( angleDeg > static_cast<int>( END_RIGHT_ANGLE ) &&
              angleDeg < static_cast<int>( BEGIN_LEFT_ANGLE ) ); // [30..70] or [110..150]

    if ( m_balls.empty() )
    {
        BallInstance primary {};
        primary.state.center = m_ball->center();
        primary.state.radius = m_ball->radius();
        primary.prevCenter = primary.state.center;
        m_balls.push_back( primary );
    }

    // Bio-AI flow scale is applied immediately at launch (exactly 1 while the Curator is inactive).
    // Launch cap: a clean clear never launches the next level above its start ceiling, and the
    // trimmed scale is the one kept in flight (no speed jump on the first brick hit).
    BallInstance& primary = m_balls.front();
    primary.baseSpeed = Physics::clampCanonicalBaseSpeed( m_currentBallSpeed, m_arenaCfg.minSpeed );
    m_appliedBioSpeedScale = Physics::launchBioSpeedScale(
        primary.baseSpeed,
        targetBioSpeedScale(),
        StageDirector::profileForStage( m_stage ).levelStartMaxSpeed );
    const float launchSpeed = Physics::effectiveBallSpeed(
        primary.baseSpeed,
        false,
        m_appliedBioSpeedScale,
        m_arenaCfg.minSpeed,
        m_arenaCfg.maxSpeed,
        AiProtocols::kLimiterMaxSpeed,
        Physics::bioDampFloorSpeed( primary.baseSpeed ) );

    const float rad = glm::radians( static_cast<float>( angleDeg ) );
    const Physics::Vec2 vel {
        launchSpeed * std::cos( rad ),
        launchSpeed * std::sin( rad )
    };
    primary.state.vel = vel;
    m_ball->setVelocity( vel );
}

void ShapesManager::run( bool bNewRound )
{
    m_state = State::RUN;
    m_smoothedPaddleVelX = 0.0f;

    if ( bNewRound )
    {
        m_isRoundCompleted = false;
        resetRoundTransients();

        m_balls.clear();
        BallInstance primary {};
        primary.state.center = m_ball->center();
        primary.state.radius = m_ball->radius();
        primary.prevCenter = primary.state.center;
        m_balls.push_back( primary );
        initBallVelocity();
    }
    syncPreviousState();
}

void ShapesManager::stop()
{
    m_state = State::STOPPED;
    clearPaddleKeys();
    m_isRoundCompleted = false;
    m_hasMouseTarget = false;
    m_particleSpawnAccum = 0.0f;
    m_paddleState.speed = 0.0f;
    resetRoundTransients();

    if ( m_balls.empty() )
    {
        BallInstance primary {};
        primary.state.center = m_ball->center();
        primary.state.radius = m_ball->radius();
        m_balls.push_back( primary );
    }
    else
    {
        m_balls.resize( 1u );
    }
    m_balls.front().state.vel = { 0.0f, 0.0f };
    m_balls.front().magLocked = false;
    m_balls.front().robotHoldSec = 0.0f;

    m_particles->clear();
    m_explosions->clear();
    syncPreviousState();
}

Physics::Aabb ShapesManager::paddleBounds() const noexcept
{
    if ( m_paddleState.box.w <= 0.0f && m_board )
        return m_board->bounds();
    return m_paddleState.box;
}

void ShapesManager::setPaddleMouseX( float mouseX )
{
    m_mouseTargetX = mouseX;
    m_hasMouseTarget = true;
}

void ShapesManager::setRenderAlpha( float alpha )
{
    m_renderAlpha = std::isfinite( alpha ) ? std::clamp( alpha, 0.0f, 1.0f ) : 1.0f;
}

void ShapesManager::syncPreviousState()
{
    for ( auto& b : m_balls )
        b.prevCenter = b.state.center;
    m_prevPaddleX = m_paddleState.box.x;
}

void ShapesManager::updatePaddleInput( float dtSec, int remainingSteps )
{
    Physics::ArenaConfig paddleCfg = m_arenaCfg;
    const float speedScale = m_protocols.paddleSpeedScale();
    paddleCfg.paddleAccel *= speedScale;
    paddleCfg.paddleMaxSpeed *= speedScale;

    int moveDir = 0;
    if ( m_keyLeftHeld )
        moveDir = -1;
    else if ( m_keyRightHeld )
        moveDir = +1;

    if ( moveDir != 0 )
    {
        m_hasMouseTarget = false;
        Physics::updatePaddle( m_paddleState, moveDir, dtSec, paddleCfg );
    }
    else if ( m_hasMouseTarget )
    {
        if ( std::isfinite( m_mouseTargetX ) )
        {
            const float maxX = ( std::max )( 0.0f, paddleCfg.width - m_paddleState.box.w );
            const float clampedTargetX = std::clamp(
                m_mouseTargetX - 0.5f * m_paddleState.box.w, 0.0f, maxX );

            if ( m_protocols.isOverheatActive() )
            {
                // Apply real overheat speed limit to mouse control as well (risk-reward parity).
                const float maxStep = paddleCfg.paddleMaxSpeed * dtSec;
                const float diff = clampedTargetX - m_paddleState.box.x;
                if ( std::fabs( diff ) <= maxStep )
                {
                    m_paddleState.box.x = clampedTargetX;
                    if ( remainingSteps <= 1 )
                        m_hasMouseTarget = false;
                }
                else
                {
                    m_paddleState.box.x = std::clamp(
                        m_paddleState.box.x + ( diff > 0.0f ? maxStep : -maxStep ),
                        0.0f,
                        maxX );
                }
                m_paddleState.speed = 0.0f;
            }
            else if ( remainingSteps <= 1 )
            {
                Physics::setPaddleTargetX( m_paddleState, m_mouseTargetX, paddleCfg );
                m_hasMouseTarget = false;
            }
            else
            {
                const float stepX = m_paddleState.box.x +
                    ( clampedTargetX - m_paddleState.box.x ) / static_cast<float>( remainingSteps );
                m_paddleState.box.x = std::clamp( stepX, 0.0f, maxX );
                m_paddleState.speed = 0.0f;
            }
        }
        else
        {
            m_hasMouseTarget = false;
        }
    }
    else
    {
        Physics::updatePaddle( m_paddleState, 0, dtSec, paddleCfg );
    }

    if ( isRunning() && m_isRobot && moveDir == 0 && !m_balls.empty() )
    {
        m_robotBallScratch.clear();
        m_robotBallScratch.reserve( m_balls.size() );
        for ( const auto& b : m_balls )
            m_robotBallScratch.push_back( b.state );
        const std::size_t primaryIdx = AiProtocols::selectPrimaryBallIndex( m_robotBallScratch, m_paddleState.box.top() );
        const bool overheat = m_protocols.isOverheatActive();

        std::array<RobotTactics::CapsuleView, AiProtocols::kMaxActiveCapsules> capViews {};
        std::size_t capCount = 0u;
        for ( const auto& cap : m_capsules )
        {
            if ( capCount >= RobotTactics::kMaxCapsules )
                break;
            if ( !cap.active || cap.kind == AiProtocols::ProtocolKind::None )
                continue;
            RobotTactics::CapsuleView& view = capViews[ capCount++ ];
            view.x = cap.box.center().x;
            view.y = cap.box.bottom();
            view.w = cap.box.w;
            view.h = cap.box.h;
            view.vy = cap.fallSpeed;
            view.kind = cap.kind;
        }

        RobotTactics::RuntimeContext ctx {};
        ctx.dryBounces = m_robotDryBounces;
        ctx.allowEmergencyCatch = !overheat;
        ctx.pierceActive = m_protocols.isPierceActive();
        ctx.activeBallCount = m_balls.size();
        ctx.profile = RobotTactics::mapCuratorAdvice( m_curatorAdvice, overheat, m_robotDryBounces );

        const BallInstance& primary = m_balls[ primaryIdx ];
        const RobotTactics::TacticalDecision decision = primary.magLocked
            ? RobotTactics::computeMagLockAimTarget(
                  primary.state,
                  primary.magLaunchVel,
                  primary.magOffsetX,
                  AiProtocols::kRobotMagHoldSec - primary.robotHoldSec,
                  m_paddleState.box,
                  m_physBricks.data(),
                  m_physBricks.size(),
                  paddleCfg,
                  ctx )
            : RobotTactics::computeTacticalTarget(
                  primary.state,
                  m_paddleState.box,
                  m_physBricks.data(),
                  m_physBricks.size(),
                  capViews.data(),
                  capCount,
                  paddleCfg,
                  ctx );

        RobotTactics::updateTacticalRobotPaddle( m_paddleState, primary.state, decision, dtSec, paddleCfg, !overheat );
    }

    m_board->moveTo( m_paddleState.box.x, m_paddleState.box.y );
}

void ShapesManager::update( double deltaTimeSec, int remainingSteps )
{
    if ( isPaused() || m_size.x < 1 || m_size.y < 1 || !std::isfinite( deltaTimeSec ) )
        return;

    if ( m_isRoundCompleted && m_explosions->empty() )
    {
        stop();
        updateBallPosition( m_board->bounds(), true );
        queueCommandEvent( m_eventHandler, wxEVT_ROUND_COMPLETED );
        return;
    }

    const float dtSec = std::clamp( static_cast<float>( deltaTimeSec ), 0.0f, 0.05f );
    m_paddleRecoil.step( dtSec );
    if ( m_paddleSkillFlashSec > 0.0f )
        m_paddleSkillFlashSec = ( std::max )( 0.0f, m_paddleSkillFlashSec - dtSec );
    m_bricks->updateVisuals( dtSec );
    m_explosions->update( dtSec );

    if ( m_paddleState.box.w <= 0.0f || m_paddleState.box.h <= 0.0f )
    {
        m_paddleState.box = m_board->bounds();
        syncPreviousState();
    }

    const auto& brickList = m_bricks->items();
    // Rebuild the physics mirror only after a level load or brick damage (not on every 120 Hz tick).
    if ( isRunning() && !m_isRoundCompleted && ( m_physBricksDirty || m_physBricks.size() != brickList.size() ) )
    {
        syncPhysBricksFromBricks();
        m_physBricksDirty = false;
    }

    // Snapshot previous authoritative physics state before advancing this fixed tick
    for ( auto& b : m_balls )
        b.prevCenter = b.state.center;
    m_prevPaddleX = m_paddleState.box.x;

    const float prevPaddleX = m_paddleState.box.x;
    updatePaddleInput( dtSec, remainingSteps );
    const float paddleDeltaX = m_paddleState.box.x - prevPaddleX;
    m_smoothedPaddleVelX = Physics::smoothPaddleVelX(
        m_smoothedPaddleVelX, paddleDeltaX, dtSec, m_arenaCfg.paddleMaxSpeed );
    // Skill Shot reads the recent 60 ms peak, so a crisp flick right before impact still counts.
    m_paddleVelPeak.push( m_smoothedPaddleVelX, dtSec );
    const float skillPaddleVelX = Physics::skillShotPaddleVelX( m_smoothedPaddleVelX, m_paddleVelPeak.peak() );

    if ( isRunning() )
    {
        if ( !m_isRoundCompleted )
        {
            const AiProtocols::StepOutcome protoStep = m_protocols.step( dtSec );
            if ( protoStep.magLockExpired && releaseMagLockedBalls() )
                m_sfxQueue.push( SfxQueue::Kind::PaddlePing, kMagAutoReleasePitch );
            if ( protoStep.limiterExpired )
            {
                // Canonical baseSpeed already holds every brick / EM gain made during the burst.
                for ( auto& b : m_balls )
                    applyBallEffectiveSpeed( b );
            }

            // Advance falling protocol capsules and activate any caught by the manipulator
            const auto caughtProtocols = AiProtocols::stepCapsules( m_capsules, m_paddleState.box, dtSec );
            for ( const auto kind : caughtProtocols )
                activateProtocol( kind );

            static thread_local std::mt19937 protocolRng( std::random_device {}() );
            std::uniform_int_distribution<unsigned int> protocolRollDist( 0u, 99u );

            bool hitWallAny = false;
            float maxWallSpeed = 0.0f;
            bool hitPaddleAny = false;
            bool skillShotAny = false;
            float maxPaddleSpeed = 0.0f;
            bool armorHitOccurred = false;
            bool hitThreshold = false;
            bool hitMax = false;
            bool lastKillWasChainBlast = false;
            bool lastKillWasReactiveRed = false;

            const float ballRadius = m_ball->radius();
            const unsigned int scoreMult = m_protocols.scoreMultiplier();
            const bool pierceActive = m_protocols.isPierceActive();
            unsigned int curatorBricksDestroyed = 0u;
            m_lostFlags.assign( m_balls.size(), 0u );

            for ( std::size_t ballIdx = 0u; ballIdx < m_balls.size(); ++ballIdx )
            {
                BallInstance& inst = m_balls[ ballIdx ];
                inst.state.radius = ballRadius;
                if ( !( inst.baseSpeed > 0.0f ) || !std::isfinite( inst.baseSpeed ) )
                    inst.baseSpeed = Physics::clampCanonicalBaseSpeed( m_currentBallSpeed, m_arenaCfg.minSpeed );

                if ( inst.magLocked )
                {
                    const float minX = ballRadius;
                    const float maxX = ( std::max )( minX, m_arenaCfg.width - ballRadius );
                    inst.state.center.x = std::clamp( m_paddleState.box.x + inst.magOffsetX, minX, maxX );
                    inst.state.center.y = m_paddleState.box.top() + ballRadius + 1e-3f;

                    if ( m_isRobot )
                    {
                        inst.robotHoldSec += dtSec;
                        if ( inst.robotHoldSec >= AiProtocols::kRobotMagHoldSec )
                        {
                            if ( releaseMagLockedBalls() )
                                m_sfxQueue.push( SfxQueue::Kind::PaddlePing, kMagAutoReleasePitch );
                        }
                    }
                    continue;
                }

                const Physics::StepEvents ev = Physics::stepBall(
                    inst.state,
                    m_paddleState.box,
                    m_physBricks,
                    dtSec,
                    m_arenaCfg,
                    paddleDeltaX,
                    skillPaddleVelX,
                    pierceActive );

                if ( ev.hitWall )
                {
                    hitWallAny = true;
                    maxWallSpeed = ( std::max )( maxWallSpeed, ev.wallImpactSpeed );
                }

                if ( ev.hitPaddle )
                {
                    hitPaddleAny = true;
                    maxPaddleSpeed = ( std::max )( maxPaddleSpeed, ev.paddleImpactSpeed );
                    ++m_robotDryBounces;
                    m_resonance.onPaddleHit();

                    // Endgame stall relief: one diegetic capsule per dry streak (the player chooses
                    // whether to catch it).
                    if ( Physics::shouldDropDryBounceCapsule(
                             m_robotDryBounces, m_dryBounceCapsuleDropped, m_capsules.size(), AiProtocols::kMaxActiveCapsules ) )
                        dropDryBounceCapsule();

                    if ( ev.skillShot )
                    {
                        skillShotAny = true;
                        m_curatorSkillShotImpulse = 1.0f;
                        m_paddleRecoil.trigger( Resonance::PaddleRecoil::kMaxOffsetPx );
                        m_paddleSkillFlashSec = 0.16f;
                        m_particles->spawnBurst(
                            ev.skillShotPos,
                            ev.skillShotDir,
                            18u,
                            glm::vec4( 1.0f, 0.88f, 0.45f, 1.0f ) );
                        ++m_roundSkillShots;
                        if ( !m_vectorCutAnnounced && m_roundSkillShots >= StageDirector::kSkillShotTelemetryThreshold )
                        {
                            m_vectorCutAnnounced = true;
                            queueCommandEvent(
                                m_eventHandler,
                                wxEVT_TELEMETRY_SIGNAL,
                                static_cast<int>( StageDirector::TelemetryEvent::VectorCut ) );
                        }
                    }
                    else
                    {
                        m_paddleRecoil.trigger();
                    }

                    if ( ev.hitPaddleTop )
                    {
                        // Contact-only Bio-AI flow step (every flight arc stays Newtonian). Skill
                        // Shot bounces and LimiterOff keep their earned peak: no downward damping.
                        const bool allowDown = !ev.skillShot && !m_protocols.isLimiterActive();
                        const float prevScale = m_appliedBioSpeedScale;
                        m_appliedBioSpeedScale = Physics::stepBioSpeedScaleOnContact(
                            m_appliedBioSpeedScale, targetBioSpeedScale(), allowDown );
                        if ( ev.skillShot )
                        {
                            // Canonical Skill Shot burst, capped at the canonical 520 px/s ceiling.
                            inst.baseSpeed = Physics::clampCanonicalBaseSpeed(
                                inst.baseSpeed * m_arenaCfg.skillShotSpeedMultiplier, m_arenaCfg.minSpeed );
                            m_currentBallSpeed = inst.baseSpeed;
                        }
                        // Dry-bounce anti-stall: contact-only canonical step from the 3rd dry bounce.
                        const float preDryBase = inst.baseSpeed;
                        inst.baseSpeed = Physics::dryBounceBoostedBaseSpeed( inst.baseSpeed, m_robotDryBounces, m_arenaCfg.minSpeed );
                        const bool dryBoosted = inst.baseSpeed != preDryBase;
                        if ( dryBoosted )
                            m_currentBallSpeed = inst.baseSpeed;
                        if ( m_appliedBioSpeedScale != 1.0f || ev.skillShot || dryBoosted || m_appliedBioSpeedScale != prevScale )
                            applyBallEffectiveSpeed( inst );
                    }

                    if ( ev.hitPaddleTop && m_protocols.isMagLockActive() && m_protocols.consumeMagLockCharge() )
                    {
                        inst.magLocked = true;
                        inst.robotHoldSec = 0.0f;
                        inst.magLaunchVel = inst.state.vel;
                        inst.state.vel = { 0.0f, 0.0f };
                        const float maxOff = ( std::max )( ballRadius, m_paddleState.box.w - ballRadius );
                        inst.magOffsetX = std::clamp( inst.state.center.x - m_paddleState.box.x, ballRadius, maxOff );
                        inst.state.center.y = m_paddleState.box.top() + ballRadius + 1e-3f;
                    }
                }

                if ( !ev.hitBricks.empty() )
                {
                    // stepBall() already mirrored direct hits into m_physBricks; resync next tick.
                    m_physBricksDirty = true;
                    m_robotDryBounces = 0;
                    m_dryBounceCapsuleDropped = false;
                    unsigned int emBoostCount = 0u;
                    unsigned int directDestroyed = 0u;
                    std::vector<std::size_t> directRedDetonators;

                    auto awardDestruction = [ & ]( const brickPtr& destroyedBrick )
                    {
                        m_explosions->add( destroyedBrick );
                        ++curatorBricksDestroyed;
                        const auto role = BrickMechanics::roleForType( static_cast<unsigned char>( destroyedBrick->type() ) );
                        Resonance::HitResult hit = m_resonance.onBrickHit();
                        unsigned int scoreAward = hit.scoreDelta;
                        if ( role == BrickMechanics::BrickRole::ProtocolContainer )
                        {
                            // YELLOW protocol container: bonus resonance step + 2x score + protocol capsule drop
                            const Resonance::HitResult bonus = m_resonance.onBrickHit();
                            hit.crossedHitStopThreshold = hit.crossedHitStopThreshold || bonus.crossedHitStopThreshold;
                            hit.multiplier = bonus.multiplier;
                            hit.streak = bonus.streak;
                            scoreAward = bonus.scoreDelta * 2u;

                            if ( m_protocols.spawnCooldownSec <= 0.0f &&
                                 m_capsules.size() < AiProtocols::kMaxActiveCapsules )
                            {
                                const auto box = destroyedBrick->bounds();
                                const auto kind = AiProtocols::selectNextProtocolWithBias(
                                    m_balls.size(),
                                    m_stageIncidents,
                                    protocolRollDist( protocolRng ),
                                    m_curatorAdvice.active ? static_cast<std::int8_t>( m_curatorAdvice.protocolBias )
                                                           : std::int8_t { 0 } );
                                AiProtocols::ProtocolCapsule cap {};
                                cap.kind = kind;
                                cap.box = {
                                    box.x + 0.5f * ( box.w - AiProtocols::kCapsuleWidth ),
                                    box.y + 0.5f * ( box.h - AiProtocols::kCapsuleHeight ),
                                    AiProtocols::kCapsuleWidth,
                                    AiProtocols::kCapsuleHeight
                                };
                                cap.fallSpeed = AiProtocols::kCapsuleFallSpeed * curatorStageProfile().capsuleFallScale;
                                cap.active = true;
                                m_capsules.push_back( cap );
                                m_protocols.spawnCooldownSec = AiProtocols::kCapsuleSpawnCooldownSec;
                            }
                        }
                        scoreAward *= scoreMult;

                        if ( hit.multiplier >= Resonance::kMaxMultiplier && !m_plasmaPeakAnnounced )
                        {
                            m_plasmaPeakAnnounced = true;
                            queueCommandEvent(
                                m_eventHandler,
                                wxEVT_TELEMETRY_SIGNAL,
                                static_cast<int>( StageDirector::TelemetryEvent::PlasmaPeak ) );
                        }
                        if ( hit.crossedHitStopThreshold )
                        {
                            hitThreshold = true;
                            if ( hit.multiplier >= Resonance::kMaxMultiplier )
                                hitMax = true;
                        }
                        // Sound now (drained before this frame is presented); the score event only
                        // feeds the HUD in MainFrame.
                        m_sfxQueue.push( SfxQueue::Kind::DestroyBrick,
                                         Resonance::pitchForStreak( hit.streak > 0u ? hit.streak : 1u ) );
                        queueCommandEvent(
                            m_eventHandler,
                            wxEVT_CURRENT_SCORE_INCREASED,
                            static_cast<int>( scoreAward ),
                            static_cast<long>( hit.streak ) );
                    };

                    // Final-brick facts are tick-order independent: a seam / Pierce multi-hit that
                    // destroys a RED cell together with another brick still reports the RED finish.
                    lastKillWasReactiveRed = false;
                    for ( const std::size_t idx : ev.hitBricks )
                    {
                        if ( idx < brickList.size() )
                        {
                            const auto& brick = brickList[ idx ];
                            if ( !brick->isAlive() )
                                continue;

                            bool destroyed = false;
                            if ( pierceActive )
                            {
                                brick->kill();
                                destroyed = true;
                            }
                            else
                            {
                                destroyed = brick->takeDamage( 1u );
                            }

                            if ( !destroyed )
                            {
                                armorHitOccurred = true;
                                continue;
                            }
                            ++directDestroyed;

                            const auto role = BrickMechanics::roleForType( static_cast<unsigned char>( brick->type() ) );
                            if ( role == BrickMechanics::BrickRole::EmAccelerator )
                                ++emBoostCount;
                            else if ( role == BrickMechanics::BrickRole::ReactiveCell )
                                directRedDetonators.push_back( idx );

                            lastKillWasChainBlast = false;
                            if ( role == BrickMechanics::BrickRole::ReactiveCell )
                                lastKillWasReactiveRed = true;
                            awardDestruction( brick );
                        }
                    }

                    // RED reactive energy cells: depth-capped 3x3 chain detonation
                    if ( !directRedDetonators.empty() )
                    {
                        std::vector<BrickMechanics::BlastBrick> blastGrid;
                        blastGrid.reserve( brickList.size() );
                        for ( const auto& b : brickList )
                        {
                            const auto box = b->bounds();
                            blastGrid.push_back( BrickMechanics::BlastBrick {
                                { box.x + 0.5f * box.w, box.y + 0.5f * box.h },
                                { box.w, box.h },
                                static_cast<unsigned char>( b->type() ),
                                b->hp(),
                                b->isAlive()
                            } );
                        }

                        const BrickMechanics::BlastResult blast = BrickMechanics::resolveBlastChain(
                            blastGrid,
                            directRedDetonators,
                            BrickMechanics::kMaxChainDepth );

                        for ( const auto& [ idx, dmg ] : blast.survivedDamaged )
                        {
                            if ( idx < brickList.size() && brickList[ idx ]->isAlive() )
                            {
                                brickList[ idx ]->takeDamage( dmg );
                                armorHitOccurred = true;
                            }
                        }

                        for ( const std::size_t idx : blast.destroyedIndices )
                        {
                            if ( idx < brickList.size() && brickList[ idx ]->isAlive() )
                            {
                                brickList[ idx ]->kill();
                                lastKillWasChainBlast = true;
                                lastKillWasReactiveRed = false;
                                awardDestruction( brickList[ idx ] );
                            }
                        }

                        if ( !blast.destroyedIndices.empty() || !blast.survivedDamaged.empty() )
                        {
                            hitThreshold = true;
                            hitMax = true;
                            // Immediate resync: later balls in this tick must not bounce off detonated bricks.
                            syncPhysBricksFromBricks();
                            m_physBricksDirty = false;
                        }
                    }

                    // Canonical speed advance: per-brick step, then the PURPLE EM accelerator surge
                    // (strictly clamped to the canonical 520 px/s ceiling). The flying speed is derived forward.
                    float base = Physics::clampCanonicalBaseSpeed(
                        inst.baseSpeed + m_arenaCfg.speedStepOnBrick * static_cast<float>( directDestroyed ),
                        m_arenaCfg.minSpeed );
                    for ( unsigned int i = 0u; i < emBoostCount; ++i )
                        base = BrickMechanics::applyEmBoost( base, m_arenaCfg.minSpeed, Physics::kCanonicalMaxSpeed );
                    inst.baseSpeed = Physics::clampCanonicalBaseSpeed( base, m_arenaCfg.minSpeed );
                    m_currentBallSpeed = inst.baseSpeed;
                    applyBallEffectiveSpeed( inst );

                    if ( m_bricks->empty() )
                        break;
                }

                if ( ev.ballLost )
                    m_lostFlags[ ballIdx ] = 1u;
            }

            stepCuratorCounters( dtSec, curatorBricksDestroyed );

            if ( hitWallAny )
                m_sfxQueue.push( SfxQueue::Kind::WallPong, Resonance::impactPitchForSpeed( maxWallSpeed, false ) );

            if ( hitPaddleAny )
                m_sfxQueue.push( SfxQueue::Kind::PaddlePing, Resonance::impactPitchForSpeed( maxPaddleSpeed, skillShotAny ) );

            if ( armorHitOccurred )
                m_sfxQueue.push( SfxQueue::Kind::ArmorHit, 1.25f );

            const bool justCompleted = m_bricks->empty();
            if ( justCompleted )
            {
                m_isRoundCompleted = true;
                releaseMagLockedBalls();
                m_protocols.reset();
                m_capsules.clear();
                m_pendingImpact = true;
                m_pendingImpactMaxOrFinal = true;
                m_pendingHighSpeedCapture = true;
                m_pendingHighSpeedChainBlast = lastKillWasChainBlast;
                m_pendingHighSpeedReactiveRed = lastKillWasReactiveRed;
                m_pendingHighSpeedResonance = m_resonance.multiplier();
                unsigned int liveOrbs = 0u;
                for ( std::size_t i = 0u; i < m_balls.size(); ++i )
                    liveOrbs += ( m_lostFlags[ i ] == 0u ) ? 1u : 0u;
                m_pendingHighSpeedBallCount = liveOrbs;
            }
            else
            {
                // Prune balls that fell below the chamber floor
                for ( std::size_t i = m_balls.size(); i > 0u; --i )
                {
                    if ( m_lostFlags[ i - 1u ] != 0u )
                        m_balls.erase( m_balls.begin() + static_cast<std::ptrdiff_t>( i - 1u ) );
                }

                if ( m_balls.empty() )
                {
                    stop();
                    updateBallPosition( m_board->bounds(), true );
                    queueCommandEvent( m_eventHandler, wxEVT_BALL_LOST );
                    return;
                }

                // Keep legacy m_ball sprite synchronized with lead ball
                m_ball->moveTo( m_balls.front().state.center - glm::vec2( ballRadius ) );
                m_ball->setVelocity( m_balls.front().state.vel );

                if ( hitThreshold )
                {
                    m_pendingImpact = true;
                    m_pendingImpactMaxOrFinal = m_pendingImpactMaxOrFinal || hitMax;
                }
            }
        }

        stepOrbPlasma( dtSec, true );
    }
    else if ( isStopped() )
    {
        updateBallPosition( m_board->bounds(), false );
        stepOrbPlasma( dtSec, false );
    }
}

void ShapesManager::renderFrame()
{
    const float alpha = m_renderAlpha;
    const float authPaddleX = m_paddleState.box.x;
    const float authPaddleY = m_paddleState.box.y;
    const float interpPaddleX = glm::mix( m_prevPaddleX, authPaddleX, alpha );
    const float visualPaddleY = ( std::max )( 0.0f, authPaddleY - m_paddleRecoil.offsetY );

    const float r = m_ball->radius();
    const glm::vec2 leadCenter = m_balls.empty() ? m_ball->center() : m_balls.front().state.center;

    // Restore authoritative physics positions on scope exit so no caller can ever read interpolated coords.
    const auto restorer = makeScopeExit( [ this, authPaddleX, authPaddleY, r, leadCenter ]() {
        if ( m_paddleState.box.w > 0.0f )
            m_board->moveTo( authPaddleX, authPaddleY );
        if ( r > 0.0f )
            m_ball->moveTo( leadCenter - glm::vec2( r ) );
    } );

    if ( m_paddleState.box.w > 0.0f )
        m_board->moveTo( interpPaddleX, visualPaddleY );

    m_renderer->selectShader();

    // Manipulator visual state: Skill Shot flash -> Overheat penalty -> Mag-Lock ready -> normal
    if ( m_paddleSkillFlashSec > 0.0f )
    {
        const float t = std::clamp( m_paddleSkillFlashSec / 0.16f, 0.0f, 1.0f );
        const glm::vec3 tint = glm::mix( glm::vec3( 1.0f ), glm::vec3( 1.50f, 1.38f, 1.08f ), t );
        m_board->drawTinted( m_renderer, tint );
    }
    else if ( m_protocols.isOverheatActive() )
    {
        m_board->drawTinted( m_renderer, glm::vec3( 1.20f, 0.45f, 0.40f ) );
    }
    else if ( m_protocols.isMagLockActive() || hasMagLockedBalls() )
    {
        m_board->drawTinted( m_renderer, glm::vec3( 0.65f, 1.15f, 0.80f ) );
    }
    else
    {
        m_board->draw( m_renderer );
    }

    // Render plasma shell (even at rest / pause) and volumetric trail behind orbs
    m_particles->draw();
    m_renderer->selectShader();

    if ( !m_isRoundCompleted )
    {
        m_bricks->draw( m_renderer );

        // Falling AI protocol capsules (GPU-first: dedicated 4-cell atlas + single SpriteRenderer VBO)
        if ( !m_capsules.empty() )
        {
            const bool useCapsuleAtlas = ( m_capsuleSprite && m_capsuleSprite->ID != 0 && m_capsuleSprite->Width > 0 );
            if ( useCapsuleAtlas )
                m_capsuleSprite->bind();

            for ( const auto& cap : m_capsules )
            {
                if ( !cap.active )
                    continue;
                if ( useCapsuleAtlas )
                {
                    m_renderer->drawSprite(
                        { cap.box.x, cap.box.y },
                        { cap.box.w, cap.box.h },
                        { 1.0f, 1.0f, 1.0f },
                        AiProtocols::capsuleUvRect( cap.kind ) );
                }
                else
                {
                    m_board->drawRectTinted(
                        m_renderer,
                        { cap.box.x, cap.box.y },
                        { cap.box.w, cap.box.h },
                        AiProtocols::capsuleTint( cap.kind ) );
                }
            }
        }

        // Active plasma orbs (1..3 balls) with protocol tint
        glm::vec3 ballTint { 1.0f, 1.0f, 1.0f };
        if ( m_protocols.isPierceActive() )
            ballTint = { 1.35f, 0.72f, 0.35f };
        else if ( m_protocols.isLimiterActive() )
            ballTint = { 1.25f, 1.15f, 0.65f };

        for ( const auto& b : m_balls )
        {
            const glm::vec2 interpCenter = glm::mix( b.prevCenter, b.state.center, alpha );
            m_ball->moveTo( interpCenter - glm::vec2( r ) );
            m_ball->drawTinted( m_renderer, ballTint );
        }
    }

    m_explosions->draw( m_renderer );
}
