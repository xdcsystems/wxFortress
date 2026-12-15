#include <cstring>
#include <limits>
#include <string>
#include <gtest/gtest.h>

#include "CuratorVoice.hpp"

using CuratorVoice::Decision;
using CuratorVoice::GateState;
using CuratorVoice::Id;
using CuratorVoice::Priority;

namespace
{
    // Advances the gate by totalSec in 0.1 s steps.
    void advance( GateState& g, double totalSec )
    {
        for ( double t = 0.0; t < totalSec - 1e-9; t += 0.1 )
            g.step( 0.1 );
    }
} // namespace

TEST( CuratorVoiceTest, SpecTableCoversAllTenVoices )
{
    EXPECT_EQ( CuratorVoice::kCount, 10u );
    for ( std::size_t i = 0; i < CuratorVoice::kCount; ++i )
    {
        const auto& spec = CuratorVoice::specFor( static_cast<Id>( i ) );
        ASSERT_NE( spec.filename, nullptr );
        const std::string name( spec.filename );
        EXPECT_EQ( name.rfind( "curator_", 0 ), 0u ) << name;
        ASSERT_GT( name.size(), 4u );
        EXPECT_EQ( name.substr( name.size() - 4 ), ".ogg" ) << name;
        EXPECT_GE( static_cast<int>( spec.priority ), static_cast<int>( Priority::Telemetry ) );
        EXPECT_LE( static_cast<int>( spec.priority ), static_cast<int>( Priority::Critical ) );
        EXPECT_GE( spec.perClipCooldownSec, 0.0 );
        // Only deferrable clips carry a pending TTL.
        EXPECT_EQ( spec.deferIfBlocked, spec.pendingTtlSec > 0.0 ) << name;
        for ( std::size_t j = 0; j < i; ++j )
            EXPECT_STRNE( spec.filename, CuratorVoice::specFor( static_cast<Id>( j ) ).filename );
    }
    EXPECT_STREQ( CuratorVoice::specFor( Id::StageRecalibrate ).filename, "curator_stage_recalibrate.ogg" );
    EXPECT_EQ( CuratorVoice::specFor( Id::Breach ).priority, Priority::High );
    EXPECT_TRUE( CuratorVoice::specFor( Id::Breach ).deferIfBlocked );
    EXPECT_EQ( CuratorVoice::specFor( Id::StageNominal ).priority, Priority::Critical );
    EXPECT_EQ( CuratorVoice::specFor( Id::Escalation ).priority, Priority::Telemetry );
    EXPECT_FALSE( CuratorVoice::isValid( Id::Count ) );
}

TEST( CuratorVoiceTest, TelemetryGlobalAndPerClipCooldownPreventsSpam )
{
    EXPECT_DOUBLE_EQ( CuratorVoice::Config {}.globalCooldownSec, 6.0 );
    GateState g {};
    EXPECT_EQ( g.request( Id::PlasmaPeak, false, false ), Decision::PlayNow );
    // Global cooldown (6.0 s) blocks any other telemetry line.
    EXPECT_EQ( g.request( Id::VectorCut, false, false ), Decision::Drop );
    advance( g, 5.9 );
    EXPECT_EQ( g.request( Id::VectorCut, false, false ), Decision::Drop );
    advance( g, 0.2 );
    EXPECT_EQ( g.request( Id::VectorCut, false, false ), Decision::PlayNow );    // 6.1 s

    // 10.1 s after the first PlasmaPeak: its own clip cooldown is over, the global one is not.
    advance( g, 4.0 );
    EXPECT_EQ( g.request( Id::PlasmaPeak, false, false ), Decision::Drop );
    advance( g, 2.1 );
    EXPECT_EQ( g.request( Id::PlasmaPeak, false, false ), Decision::PlayNow );   // 12.2 s

    // Per-clip cooldown (10 s) outlives the global one (6 s).
    advance( g, 6.1 );
    EXPECT_EQ( g.request( Id::PlasmaPeak, false, false ), Decision::Drop );      // 6.1 s: per-clip CD
    EXPECT_EQ( g.request( Id::Escalation, false, false ), Decision::PlayNow );

    // Robot toggles only apply the short toggle cooldown, not the 6.0 s global one.
    GateState r {};
    EXPECT_EQ( r.request( Id::RobotOn, false, false ), Decision::PlayNow );
    EXPECT_NEAR( r.globalCooldownRemaining, 0.4, 1e-12 );
    advance( r, 0.5 );
    EXPECT_EQ( r.request( Id::Escalation, false, false ), Decision::PlayNow );
    // High priority ignores the global cooldown, but honours its own clip cooldown.
    EXPECT_EQ( r.request( Id::RobotOff, false, false ), Decision::PlayNow );
    EXPECT_EQ( r.request( Id::RobotOff, false, false ), Decision::Drop );
}

TEST( CuratorVoiceTest, InterruptPolicyRespectsPriorityTiers )
{
    // Telemetry never interrupts a playing voice.
    GateState g {};
    ASSERT_EQ( g.request( Id::PlasmaPeak, false, false ), Decision::PlayNow );
    g.globalCooldownRemaining = 0.0;
    EXPECT_EQ( g.request( Id::Escalation, true, false ), Decision::Drop );

    // High interrupts Telemetry.
    EXPECT_EQ( g.request( Id::RobotOn, true, false ), Decision::PlayNow );
    EXPECT_EQ( g.activePriority, Priority::High );
    // RobotOn / RobotOff interrupt each other (quick reversal).
    advance( g, 0.5 );
    EXPECT_EQ( g.request( Id::RobotOff, true, false ), Decision::PlayNow );
    advance( g, 0.5 );
    EXPECT_EQ( g.request( Id::RobotOn, true, false ), Decision::PlayNow );

    // Breach interrupts Telemetry ...
    GateState b {};
    ASSERT_EQ( b.request( Id::ProtocolRisk, false, false ), Decision::PlayNow );
    EXPECT_EQ( b.request( Id::Breach, true, false ), Decision::PlayNow );
    // ... but a robot toggle never cuts the breach line.
    EXPECT_EQ( b.request( Id::RobotOn, true, false ), Decision::Drop );

    // Critical interrupts everything and bypasses the global cooldown.
    EXPECT_GT( b.globalCooldownRemaining, 0.0 );
    EXPECT_EQ( b.request( Id::StageStable, true, false ), Decision::PlayNow );
    EXPECT_EQ( b.activePriority, Priority::Critical );
    // Nothing below Critical interrupts a stage verdict; the breach line waits (deferrable).
    advance( b, 5.0 );
    EXPECT_EQ( b.request( Id::RobotOff, true, false ), Decision::Drop );
    EXPECT_EQ( b.request( Id::Breach, true, false ), Decision::QueuePending );
    EXPECT_EQ( b.request( Id::StageRecalibrate, true, false ), Decision::PlayNow );
}

TEST( CuratorVoiceTest, BlockingSfxPreventsClashesAndDefersCriticalEvents )
{
    GateState g {};
    // Telemetry and robot toggles are dropped while a blocking SFX plays.
    EXPECT_EQ( g.request( Id::Escalation, false, true ), Decision::Drop );
    EXPECT_EQ( g.request( Id::RobotOn, false, true ), Decision::Drop );
    EXPECT_FALSE( g.hasPending );

    // Breach is deferred ...
    EXPECT_EQ( g.request( Id::Breach, false, true ), Decision::QueuePending );
    ASSERT_TRUE( g.hasPending );
    EXPECT_EQ( g.pendingId, Id::Breach );
    EXPECT_NEAR( g.pendingTtlRemaining, 4.5, 1e-12 );
    // ... and a stage verdict (higher priority) replaces it in the single slot.
    EXPECT_EQ( g.request( Id::StageNominal, false, true ), Decision::QueuePending );
    EXPECT_EQ( g.pendingId, Id::StageNominal );
    EXPECT_NEAR( g.pendingTtlRemaining, 6.5, 1e-12 );
    // A lower priority clip never evicts the verdict.
    EXPECT_EQ( g.request( Id::Breach, false, true ), Decision::Drop );
    EXPECT_EQ( g.pendingId, Id::StageNominal );

    Id out = Id::Count;
    advance( g, 2.0 );
    EXPECT_FALSE( g.popReadyPending( false, true, out ) ); // still blocked
    EXPECT_TRUE( g.popReadyPending( false, false, out ) );  // fanfare finished
    EXPECT_EQ( out, Id::StageNominal );
    EXPECT_FALSE( g.hasPending );
    EXPECT_EQ( g.activePriority, Priority::Critical );
    // Fires exactly once.
    EXPECT_FALSE( g.popReadyPending( false, false, out ) );

    // A deferred breach behind a playing verdict waits for the voice to end.
    GateState w {};
    ASSERT_EQ( w.request( Id::StageStable, false, false ), Decision::PlayNow );
    EXPECT_EQ( w.request( Id::Breach, false, true ), Decision::QueuePending );
    EXPECT_FALSE( w.popReadyPending( true, false, out ) );
    EXPECT_TRUE( w.popReadyPending( false, false, out ) );
    EXPECT_EQ( out, Id::Breach );
    EXPECT_GT( w.globalCooldownRemaining, 4.0 ); // breach mutes telemetry afterwards
}

TEST( CuratorVoiceTest, CancelPendingAndTtlExpiry )
{
    GateState g {};
    ASSERT_EQ( g.request( Id::Breach, false, true ), Decision::QueuePending );
    g.cancelPending();
    Id out = Id::Count;
    EXPECT_FALSE( g.hasPending );
    EXPECT_FALSE( g.popReadyPending( false, false, out ) );
    EXPECT_EQ( out, Id::Count );

    // TTL expiry: a breach queued behind a jingle that never ends is discarded after 4.5 s.
    ASSERT_EQ( g.request( Id::Breach, false, true ), Decision::QueuePending );
    advance( g, 4.4 );
    EXPECT_TRUE( g.hasPending );
    advance( g, 0.2 );
    EXPECT_FALSE( g.hasPending );
    EXPECT_FALSE( g.popReadyPending( false, false, out ) );

    // reset() clears everything, including cooldowns.
    ASSERT_EQ( g.request( Id::PlasmaPeak, false, false ), Decision::PlayNow );
    g.reset();
    EXPECT_DOUBLE_EQ( g.globalCooldownRemaining, 0.0 );
    EXPECT_EQ( g.request( Id::PlasmaPeak, false, false ), Decision::PlayNow );
}

TEST( CuratorVoiceTest, StepGuardsNonFiniteAndClampsDt )
{
    GateState g {};
    ASSERT_EQ( g.request( Id::Escalation, false, false ), Decision::PlayNow );
    const double before = g.globalCooldownRemaining;

    g.step( std::numeric_limits<double>::quiet_NaN() );
    g.step( std::numeric_limits<double>::infinity() );
    g.step( -1.0 );
    g.step( 0.0 );
    EXPECT_DOUBLE_EQ( g.globalCooldownRemaining, before );

    // A 10 s hitch only advances 0.1 s.
    g.step( 10.0 );
    EXPECT_NEAR( g.globalCooldownRemaining, before - 0.1, 1e-12 );

    // Corrupt timers are reset to 0 instead of trapping the gate.
    g.globalCooldownRemaining = std::numeric_limits<double>::infinity();
    g.clipCooldownRemaining[ CuratorVoice::indexOf( Id::VectorCut ) ] = std::numeric_limits<double>::quiet_NaN();
    g.step( 0.05 );
    EXPECT_DOUBLE_EQ( g.globalCooldownRemaining, 0.0 );
    EXPECT_EQ( g.request( Id::VectorCut, false, false ), Decision::PlayNow );

    // Invalid id is always dropped.
    EXPECT_EQ( g.request( Id::Count, false, false ), Decision::Drop );
}

TEST( CuratorVoiceTest, RoundBudgetCapsProtocolRiskAndPreservesPendingAndCooldowns )
{
    const auto& risk = CuratorVoice::specFor( Id::ProtocolRisk );
    EXPECT_EQ( risk.maxPlaysPerRound, 1u );
    EXPECT_DOUBLE_EQ( risk.perClipCooldownSec, 30.0 );
    for ( std::size_t i = 0; i < CuratorVoice::kCount; ++i )
    {
        const Id id = static_cast<Id>( i );
        if ( id != Id::ProtocolRisk )
        {
            EXPECT_EQ( CuratorVoice::specFor( id ).maxPlaysPerRound, 0u ) << i;
        }
    }

    GateState g {};
    ASSERT_EQ( g.request( Id::ProtocolRisk, false, false ), Decision::PlayNow );
    EXPECT_EQ( g.roundPlayCount[ CuratorVoice::indexOf( Id::ProtocolRisk ) ], 1u );

    // A breach line queued behind the breach jingle ...
    advance( g, 6.5 );
    ASSERT_EQ( g.request( Id::Breach, false, true ), Decision::QueuePending );
    ASSERT_TRUE( g.hasPending );
    // ... is never clobbered by a budget-capped ProtocolRisk, even while the SFX blocks.
    EXPECT_EQ( g.request( Id::ProtocolRisk, false, true ), Decision::Drop );
    EXPECT_TRUE( g.hasPending );
    EXPECT_EQ( g.pendingId, Id::Breach );
    EXPECT_EQ( g.request( Id::ProtocolRisk, false, false ), Decision::Drop );

    // New round: budget re-armed, pending Breach and the 30 s clip cooldown are kept.
    const double cdBefore = g.clipCooldownRemaining[ CuratorVoice::indexOf( Id::ProtocolRisk ) ];
    const double globalBefore = g.globalCooldownRemaining;
    g.onNewRound();
    EXPECT_EQ( g.roundPlayCount[ CuratorVoice::indexOf( Id::ProtocolRisk ) ], 0u );
    EXPECT_TRUE( g.hasPending );
    EXPECT_EQ( g.pendingId, Id::Breach );
    EXPECT_DOUBLE_EQ( g.clipCooldownRemaining[ CuratorVoice::indexOf( Id::ProtocolRisk ) ], cdBefore );
    EXPECT_DOUBLE_EQ( g.globalCooldownRemaining, globalBefore );
    EXPECT_GT( cdBefore, 20.0 );

    // The pending Breach still plays once the jingle ends.
    Id out = Id::Count;
    ASSERT_TRUE( g.popReadyPending( false, false, out ) );
    EXPECT_EQ( out, Id::Breach );

    // Budget re-armed but the cross-level 30 s cooldown still blocks ...
    EXPECT_EQ( g.request( Id::ProtocolRisk, false, false ), Decision::Drop );
    EXPECT_EQ( g.roundPlayCount[ CuratorVoice::indexOf( Id::ProtocolRisk ) ], 0u ); // drops never burn the budget
    // ... until both the new round and 30 s have passed.
    advance( g, 24.0 );
    EXPECT_EQ( g.request( Id::ProtocolRisk, false, false ), Decision::PlayNow );
    EXPECT_EQ( g.request( Id::ProtocolRisk, false, false ), Decision::Drop );

    // Without a new round the budget alone keeps it silent, even after the cooldown.
    advance( g, 31.0 );
    EXPECT_EQ( g.request( Id::ProtocolRisk, false, false ), Decision::Drop );
    g.onNewRound();
    EXPECT_EQ( g.request( Id::ProtocolRisk, false, false ), Decision::PlayNow );

    // Saturating counter.
    GateState s {};
    s.roundPlayCount[ CuratorVoice::indexOf( Id::Escalation ) ] = 255u;
    EXPECT_EQ( s.request( Id::Escalation, false, false ), Decision::PlayNow );
    EXPECT_EQ( s.roundPlayCount[ CuratorVoice::indexOf( Id::Escalation ) ], 255u );
}

TEST( CuratorVoiceTest, BlockedProtocolRiskNeverBurnsTheRoundBudget )
{
    // ProtocolRisk does not defer: behind a blocking SFX (jingle) it is dropped, and a drop must
    // leave its one-per-round budget intact for the next risky activation.
    GateState g {};
    const std::size_t risk = CuratorVoice::indexOf( Id::ProtocolRisk );
    for ( int i = 0; i < 5; ++i )
    {
        EXPECT_EQ( g.request( Id::ProtocolRisk, false, true ), Decision::Drop );
        EXPECT_FALSE( g.hasPending );
        EXPECT_EQ( g.roundPlayCount[ risk ], 0u );
        EXPECT_DOUBLE_EQ( g.clipCooldownRemaining[ risk ], 0.0 );
    }
    // Behind a playing Critical voice it is dropped as well, still without spending the budget.
    advance( g, 1.0 );
    ASSERT_EQ( g.request( Id::StageNominal, false, false ), Decision::PlayNow );
    EXPECT_EQ( g.request( Id::ProtocolRisk, true, false ), Decision::Drop );
    EXPECT_EQ( g.roundPlayCount[ risk ], 0u );

    // Once nothing blocks it, the first request still plays, and only that one is counted.
    EXPECT_EQ( g.request( Id::ProtocolRisk, false, false ), Decision::PlayNow );
    EXPECT_EQ( g.roundPlayCount[ risk ], 1u );

    // Out-of-range ids never pass the budget check (no out-of-bounds read).
    EXPECT_FALSE( g.roundCapAllows( Id::Count, CuratorVoice::specFor( Id::ProtocolRisk ) ) );
    EXPECT_FALSE( g.roundCapAllows( static_cast<Id>( 200 ), CuratorVoice::specFor( Id::Escalation ) ) );
}

TEST( CuratorVoiceTest, CancelPendingBelowHighKeepsBreachAndCriticalOnly )
{
    GateState g {};
    // Nothing pending: a no-op.
    g.cancelPendingBelow( Priority::High );
    EXPECT_FALSE( g.hasPending );

    // Breach (High) survives the launch-audio cancel, but not a Critical-only keep.
    ASSERT_EQ( g.request( Id::Breach, false, true ), Decision::QueuePending );
    g.cancelPendingBelow( Priority::High );
    ASSERT_TRUE( g.hasPending );
    EXPECT_EQ( g.pendingId, Id::Breach );
    EXPECT_NEAR( g.pendingTtlRemaining, 4.5, 1e-12 ); // TTL untouched
    g.cancelPendingBelow( Priority::Critical );
    EXPECT_FALSE( g.hasPending );
    EXPECT_DOUBLE_EQ( g.pendingTtlRemaining, 0.0 );

    // Critical stage verdicts survive both.
    ASSERT_EQ( g.request( Id::StageRecalibrate, false, true ), Decision::QueuePending );
    g.cancelPendingBelow( Priority::High );
    g.cancelPendingBelow( Priority::Critical );
    ASSERT_TRUE( g.hasPending );
    EXPECT_EQ( g.pendingId, Id::StageRecalibrate );

    // A lower-priority pending line (telemetry) is dropped.
    GateState t {};
    t.hasPending = true;
    t.pendingId = Id::Escalation;
    t.pendingTtlRemaining = 2.0;
    t.cancelPendingBelow( Priority::High );
    EXPECT_FALSE( t.hasPending );
    EXPECT_DOUBLE_EQ( t.pendingTtlRemaining, 0.0 );

    // The full cancel used by stopCuratorVoice() still clears everything.
    g.cancelPending();
    EXPECT_FALSE( g.hasPending );
}

TEST( CuratorVoiceTest, VoiceBlockHelpersAreFiniteSafe )
{
    EXPECT_DOUBLE_EQ( CuratorVoice::kBallLostVoiceBlockSec, 1.3 );

    double block = CuratorVoice::kBallLostVoiceBlockSec;
    CuratorVoice::stepVoiceBlockTimer( block, 0.5 );
    EXPECT_NEAR( block, 1.2, 1e-12 ); // dt clamped to maxDtSec (0.1), like GateState::step()
    CuratorVoice::stepVoiceBlockTimer( block, std::numeric_limits<double>::quiet_NaN() );
    CuratorVoice::stepVoiceBlockTimer( block, std::numeric_limits<double>::infinity() );
    CuratorVoice::stepVoiceBlockTimer( block, -1.0 );
    CuratorVoice::stepVoiceBlockTimer( block, 0.0 );
    EXPECT_NEAR( block, 1.2, 1e-12 );
    for ( int i = 0; i < 20; ++i )
        CuratorVoice::stepVoiceBlockTimer( block, 0.1 );
    EXPECT_DOUBLE_EQ( block, 0.0 ); // never negative

    double bad = std::numeric_limits<double>::quiet_NaN();
    CuratorVoice::stepVoiceBlockTimer( bad, 0.1 );
    EXPECT_DOUBLE_EQ( bad, 0.0 );
    bad = std::numeric_limits<double>::infinity();
    CuratorVoice::stepVoiceBlockTimer( bad, 0.1 );
    EXPECT_DOUBLE_EQ( bad, 0.0 );

    // LevelComplete.wav blocks for its whole length; BallLost.wav only inside its window.
    EXPECT_TRUE( CuratorVoice::fanfareBlocksVoice( true, false, 0.0 ) );
    EXPECT_TRUE( CuratorVoice::fanfareBlocksVoice( true, true, 0.4 ) );
    EXPECT_FALSE( CuratorVoice::fanfareBlocksVoice( true, true, 0.0 ) );
    EXPECT_FALSE( CuratorVoice::fanfareBlocksVoice( false, false, 0.0 ) );
    EXPECT_FALSE( CuratorVoice::fanfareBlocksVoice( false, true, 1.0 ) );
    EXPECT_FALSE( CuratorVoice::fanfareBlocksVoice( true, true, std::numeric_limits<double>::quiet_NaN() ) );

    // Launch audio silences telemetry only.
    EXPECT_FALSE( CuratorVoice::launchAudioStopsVoice( false, Priority::Telemetry ) );
    EXPECT_TRUE( CuratorVoice::launchAudioStopsVoice( true, Priority::Telemetry ) );
    EXPECT_FALSE( CuratorVoice::launchAudioStopsVoice( true, Priority::High ) );
    EXPECT_FALSE( CuratorVoice::launchAudioStopsVoice( true, Priority::Critical ) );
}

namespace
{
    // Mirrors SoundManager's voice wiring on a 50 ms clock: updateMusic() (block timer, gate step,
    // pending release) runs first in each frame, then the game reacts (launch audio, countdown).
    struct BreachSim
    {
        static constexpr double kDt = 0.05;
        static constexpr double kBallLostLen = 3.35;
        static constexpr double kLaunchLen = 2.04;
        static constexpr double kCountdownLen = 0.98;
        static constexpr double kBreachLen = 1.83;

        GateState gate {};
        double now { 0.0 };
        double fanfareEnd { -1.0 };
        bool fanfareIsBallLost { false };
        double ballLostBlock { 0.0 };
        double launchEnd { -1.0 };
        double voiceEnd { -1.0 };
        Id voiceId { Id::Count };
        double breachStartedAt { -1.0 };
        bool breachCutEarly { false };
        bool legacyCancel { false }; // pre-fix behaviour: launch audio cancels every pending line

        bool fanfarePlaying() const { return now < fanfareEnd; }
        bool launchPlaying() const { return now < launchEnd; }
        bool voicePlaying() const { return now < voiceEnd; }
        bool blocking() const
        {
            return launchPlaying() || CuratorVoice::fanfareBlocksVoice( fanfarePlaying(), fanfareIsBallLost, ballLostBlock );
        }

        void startVoice( Id id )
        {
            voiceId = id;
            voiceEnd = now + ( id == Id::Breach ? kBreachLen : 2.0 );
            if ( id == Id::Breach )
                breachStartedAt = now;
        }

        void updateMusic()
        {
            CuratorVoice::stepVoiceBlockTimer( ballLostBlock, kDt );
            gate.step( kDt );
            Id out = Id::Count;
            if ( gate.hasPending && gate.popReadyPending( voicePlaying(), blocking(), out ) )
                startVoice( out );
        }

        void ballLost()
        {
            gate.cancelPending(); // stopCuratorVoice()
            voiceEnd = -1.0;
            fanfareEnd = now + kBallLostLen;
            fanfareIsBallLost = true;
            ballLostBlock = CuratorVoice::kBallLostVoiceBlockSec;
            if ( gate.request( Id::Breach, voicePlaying(), blocking() ) == Decision::PlayNow )
                startVoice( Id::Breach );
        }

        void launchAudio( double len )
        {
            if ( legacyCancel )
            {
                gate.cancelPending();
                voiceEnd = -1.0;
            }
            else
            {
                gate.cancelPendingBelow( Priority::High );
                if ( CuratorVoice::launchAudioStopsVoice( voicePlaying(), gate.activePriority ) )
                    voiceEnd = -1.0;
            }
            if ( voiceId == Id::Breach && breachStartedAt >= 0.0 && !voicePlaying() &&
                 now < breachStartedAt + kBreachLen )
                breachCutEarly = true;
            launchEnd = now + len;
        }

        // Space at spaceAt (< 0: never): siren, then three countdown beeps, each started in the
        // first frame the previous clip is no longer playing (RenderWindow::onIdle()).
        void run( double spaceAt, double untilSec )
        {
            int beeps = -1; // -1: not launched, 0: siren playing, 1..3: countdown beeps
            ballLost();
            while ( now < untilSec )
            {
                now += kDt;
                updateMusic();
                if ( beeps < 0 && spaceAt >= 0.0 && now >= spaceAt )
                {
                    launchAudio( kLaunchLen );
                    beeps = 0;
                }
                else if ( beeps >= 0 && beeps < 3 && !launchPlaying() )
                {
                    launchAudio( kCountdownLen );
                    ++beeps;
                }
            }
        }
    };
} // namespace

// Fast restart (Space 0.5 s after the breach): the pending Breach line survives the siren, is released
// when the siren ends (BallLost window long closed) and is not cut by the countdown beeps.
TEST( CuratorVoiceTest, FastRestartKeepsTheBreachLine )
{
    BreachSim sim {};
    sim.run( 0.5, 8.0 );
    ASSERT_GE( sim.breachStartedAt, 0.0 ) << "Breach line was dropped";
    EXPECT_GT( sim.breachStartedAt, 0.5 + BreachSim::kLaunchLen - 1e-9 ); // not over the siren
    EXPECT_LT( sim.breachStartedAt, 4.5 );                                // inside its pending TTL
    EXPECT_FALSE( sim.breachCutEarly );
    EXPECT_EQ( sim.voiceId, Id::Breach );

    // Pre-fix wiring (full cancel on launch audio) loses it: the regression this guards against.
    BreachSim legacy {};
    legacy.legacyCancel = true;
    legacy.run( 0.5, 8.0 );
    EXPECT_LT( legacy.breachStartedAt, 0.0 );
}

// No restart: the Breach line fires as soon as the 1.3 s window closes, over the BallLost tail.
TEST( CuratorVoiceTest, BreachFiresAfterTheBallLostWindowWithoutRestart )
{
    BreachSim sim {};
    sim.run( -1.0, 5.0 );
    ASSERT_GE( sim.breachStartedAt, 0.0 );
    EXPECT_GE( sim.breachStartedAt, CuratorVoice::kBallLostVoiceBlockSec - 1e-9 );
    EXPECT_LE( sim.breachStartedAt, CuratorVoice::kBallLostVoiceBlockSec + BreachSim::kDt + 1e-9 );
    EXPECT_LT( sim.breachStartedAt, BreachSim::kBallLostLen );

    // A restart after the line started does not cut it (High priority outranks the siren).
    BreachSim late {};
    late.run( 2.0, 8.0 );
    ASSERT_GE( late.breachStartedAt, 0.0 );
    EXPECT_LT( late.breachStartedAt, 1.5 );
    EXPECT_FALSE( late.breachCutEarly );
}

TEST( CuratorVoiceTest, LevelCompleteFanfareStillBlocksForItsWholeLength )
{
    GateState g {};
    // LevelComplete.wav: fanfareIsBallLost = false, no window involved.
    const bool blockingMidFanfare = CuratorVoice::fanfareBlocksVoice( true, false, 0.0 );
    ASSERT_TRUE( blockingMidFanfare );
    ASSERT_EQ( g.request( Id::StageStable, false, blockingMidFanfare ), Decision::QueuePending );
    Id out = Id::Count;
    advance( g, 4.0 );
    EXPECT_FALSE( g.popReadyPending( false, CuratorVoice::fanfareBlocksVoice( true, false, 0.0 ), out ) );
    EXPECT_TRUE( g.popReadyPending( false, CuratorVoice::fanfareBlocksVoice( false, false, 0.0 ), out ) );
    EXPECT_EQ( out, Id::StageStable );
}
