#include <limits>
#include <gtest/gtest.h>

#include "HardwareCaps.hpp"
#include "MusicGain.hpp"

TEST( HardwareCapsTest, LegacyAmdUvdFamiliesMatch )
{
    // ATI Mobility Radeon HD 3470 (RV620, 0x95C4) + representative IDs across all 12 UVD/UVD+ families
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x95C4u ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x9400u ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x9442u ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x945Au ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x9460u ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x94C3u ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x9501u ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x9515u ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x9588u ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x9598u ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x9610u ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvd( 0x9715u ) );
}

TEST( HardwareCapsTest, ModernAmdAndNonUvdRejected )
{
    EXPECT_FALSE( HardwareCaps::isLegacyAmdUvd( 0x68F9u ) ); // HD 5450 (Cedar / UVD 2.2)
    EXPECT_FALSE( HardwareCaps::isLegacyAmdUvd( 0x67DFu ) ); // RX 480 / 580 (Polaris)
    EXPECT_FALSE( HardwareCaps::isLegacyAmdUvd( 0x731Fu ) ); // RX 5700 (RDNA 1)
    EXPECT_FALSE( HardwareCaps::isLegacyAmdUvd( 0x95D0u ) ); // Adjacent family outside table
    EXPECT_FALSE( HardwareCaps::isLegacyAmdUvd( 0x0000u ) );
    EXPECT_FALSE( HardwareCaps::isLegacyAmdUvd( 0xFFFFu ) );
}

TEST( HardwareCapsTest, MaxDpb41RefFrames )
{
    EXPECT_EQ( HardwareCaps::maxDpb41RefFrames( 1024, 576 ), 11 );
    EXPECT_EQ( HardwareCaps::maxDpb41RefFrames( 1280, 720 ), 9 );
    EXPECT_EQ( HardwareCaps::maxDpb41RefFrames( 1920, 1080 ), 4 );
    EXPECT_EQ( HardwareCaps::maxDpb41RefFrames( 0, 0 ), 4 );
    EXPECT_EQ( HardwareCaps::maxDpb41RefFrames( -100, 576 ), 4 );
    EXPECT_EQ( HardwareCaps::maxDpb41RefFrames( 100000, 100000 ), 0 );
}

TEST( HardwareCapsTest, LegacyAmdUvdStreamAllowed )
{
    // Intro.mp4 profile: 1024x576, H.264 High@L4.1, 4 ref frames
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvdStreamAllowed( 41, 4, 1024, 576 ) );
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvdStreamAllowed( 41, 11, 1024, 576 ) );
    EXPECT_FALSE( HardwareCaps::isLegacyAmdUvdStreamAllowed( 41, 12, 1024, 576 ) );
    EXPECT_FALSE( HardwareCaps::isLegacyAmdUvdStreamAllowed( 51, 4, 1024, 576 ) );

    // 1080p Level 4.1 allows at most 4 ref frames
    EXPECT_TRUE( HardwareCaps::isLegacyAmdUvdStreamAllowed( 41, 4, 1920, 1080 ) );
    EXPECT_FALSE( HardwareCaps::isLegacyAmdUvdStreamAllowed( 41, 5, 1920, 1080 ) );
}

TEST( MusicGainTest, NormalHelpVictoryBaseTargets )
{
    const MusicGain::MusicGainConfig cfg {};
    MusicGain::MusicGainState st {};

    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.normalGain );

    st.inHelpMusic = true;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.helpGain );

    st.inHelpMusic = false;
    st.inVictoryMusic = true;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.victoryGain );
}

TEST( MusicGainTest, DuckingAppliesOnlyToGameplayNotHelpOrVictory )
{
    const MusicGain::MusicGainConfig cfg {};
    MusicGain::MusicGainState st {};
    st.ducked = true;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.duckedGain );

    st.inHelpMusic = true;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.helpGain );

    st.inHelpMusic = false;
    st.inVictoryMusic = true;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.victoryGain );
}

TEST( MusicGainTest, MuteOverridesAllModesAndRestoresCleanly )
{
    const MusicGain::MusicGainConfig cfg {};
    MusicGain::MusicGainState st {};
    st.ducked = true;
    st.muted = true;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), 0.0f );

    st.inVictoryMusic = true;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), 0.0f );

    st.muted = false;
    st.inVictoryMusic = false;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.duckedGain );
}

TEST( MusicGainTest, StepMusicGainSlewsSmoothlyAndClampsDt )
{
    const MusicGain::MusicGainConfig cfg {};
    MusicGain::MusicGainState st {};
    st.currentGain = cfg.duckedGain;

    // Large dt (5.0s) must be clamped to maxDtSec (0.1s) -> max step = 0.14 * 0.1 = 0.014
    ASSERT_TRUE( MusicGain::stepMusicGain( st, 5.0, cfg ) );
    EXPECT_NEAR( st.currentGain, cfg.duckedGain + 0.014f, 1e-5f );

    // Second 0.1s step reaches normalGain (0.030f)
    ASSERT_TRUE( MusicGain::stepMusicGain( st, 0.1, cfg ) );
    EXPECT_FLOAT_EQ( st.currentGain, cfg.normalGain );

    // Already at target -> no further update
    EXPECT_FALSE( MusicGain::stepMusicGain( st, 0.1, cfg ) );
    EXPECT_FALSE( MusicGain::stepMusicGain( st, 0.0, cfg ) );
    EXPECT_FALSE( MusicGain::stepMusicGain( st, -0.5, cfg ) );
    EXPECT_FALSE( MusicGain::stepMusicGain( st, std::numeric_limits<double>::quiet_NaN(), cfg ) );
    EXPECT_FALSE( MusicGain::stepMusicGain( st, std::numeric_limits<double>::infinity(), cfg ) );
}

TEST( MusicGainTest, TempDuckCountdownExpiresAndRecovers )
{
    const MusicGain::MusicGainConfig cfg {};
    MusicGain::MusicGainState st {};
    st.tempDuckRemaining = 0.25;
    st.currentGain = cfg.duckedGain;

    // 0.1s + 0.1s: still temporarily ducked
    MusicGain::stepMusicGain( st, 0.1, cfg );
    EXPECT_NEAR( st.tempDuckRemaining, 0.15, 1e-6 );
    EXPECT_FLOAT_EQ( st.currentGain, cfg.duckedGain );

    MusicGain::stepMusicGain( st, 0.1, cfg );
    EXPECT_NEAR( st.tempDuckRemaining, 0.05, 1e-6 );
    EXPECT_FLOAT_EQ( st.currentGain, cfg.duckedGain );

    // Third 0.1s step expires tempDuckRemaining and begins slewing back toward normalGain
    ASSERT_TRUE( MusicGain::stepMusicGain( st, 0.1, cfg ) );
    EXPECT_DOUBLE_EQ( st.tempDuckRemaining, 0.0 );
    EXPECT_GT( st.currentGain, cfg.duckedGain );

    // Subsequent step finishes recovery
    ASSERT_TRUE( MusicGain::stepMusicGain( st, 0.1, cfg ) );
    EXPECT_FLOAT_EQ( st.currentGain, cfg.normalGain );
}

TEST( MusicGainTest, IsTransitioningReflectsSlewTempDuckAndNonFiniteGuards )
{
    const MusicGain::MusicGainConfig cfg {};
    MusicGain::MusicGainState st {};

    EXPECT_FALSE( MusicGain::isMusicGainTransitioning( st, cfg ) );

    st.ducked = true;
    EXPECT_TRUE( MusicGain::isMusicGainTransitioning( st, cfg ) );
    for ( int i = 0; i < 10; ++i )
        MusicGain::stepMusicGain( st, 0.1, cfg );
    EXPECT_FALSE( MusicGain::isMusicGainTransitioning( st, cfg ) );

    st.tempDuckRemaining = 0.2;
    EXPECT_TRUE( MusicGain::isMusicGainTransitioning( st, cfg ) );

    // Non-finite state values must never trap the idle loop in transitioning=true
    st.tempDuckRemaining = std::numeric_limits<double>::infinity();
    st.currentGain = std::numeric_limits<float>::infinity();
    EXPECT_FALSE( MusicGain::isMusicGainTransitioning( st, cfg ) );

    st.tempDuckRemaining = std::numeric_limits<double>::quiet_NaN();
    st.currentGain = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE( MusicGain::isMusicGainTransitioning( st, cfg ) );
}

TEST( MusicGainTest, ResonanceScaleAttenuatesNormalGameplayWithoutOverridingDucked )
{
    const MusicGain::MusicGainConfig cfg {};
    MusicGain::MusicGainState st {};

    st.resonanceScale = 0.70f;
    EXPECT_NEAR( MusicGain::computeTargetMusicGain( st, cfg ), cfg.normalGain * 0.70f, 1e-6f );

    // Extreme scale clamps to 0.5f and stays >= duckedGain
    st.resonanceScale = 0.10f;
    EXPECT_NEAR( MusicGain::computeTargetMusicGain( st, cfg ), cfg.normalGain * 0.50f, 1e-6f );

    // Non-finite scale falls back cleanly to normalGain
    st.resonanceScale = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.normalGain );

    // Binary ducked / tempDuckRemaining always takes precedence over resonanceScale
    st.resonanceScale = 0.78f;
    st.ducked = true;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.duckedGain );

    // Help / victory music ignores resonanceScale
    st.ducked = false;
    st.inHelpMusic = true;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.helpGain );
}

TEST( MusicGainTest, VoiceDuckLowersGameplayAndVictoryThenRecovers )
{
    const MusicGain::MusicGainConfig cfg {};

    // Gameplay music: a voice line ducks like any other temporary duck.
    MusicGain::MusicGainState st {};
    st.voiceDuckRemaining = 0.3;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.duckedGain );

    // Victory music: the voice duck applies too (pause ducking does not, see above).
    MusicGain::MusicGainState v {};
    v.inVictoryMusic = true;
    v.currentGain = cfg.duckedGain;
    v.voiceDuckRemaining = 0.25;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( v, cfg ), cfg.duckedGain );
    EXPECT_TRUE( MusicGain::isMusicGainTransitioning( v, cfg ) );

    // Held at duckedGain while the voice speaks ...
    EXPECT_FALSE( MusicGain::stepMusicGain( v, 0.1, cfg ) );
    EXPECT_FALSE( MusicGain::stepMusicGain( v, 0.1, cfg ) );
    EXPECT_FLOAT_EQ( v.currentGain, cfg.duckedGain );
    EXPECT_NEAR( v.voiceDuckRemaining, 0.05, 1e-9 );

    // ... then slews smoothly back up to victoryGain once it expires.
    EXPECT_TRUE( MusicGain::stepMusicGain( v, 0.1, cfg ) );
    EXPECT_DOUBLE_EQ( v.voiceDuckRemaining, 0.0 );
    EXPECT_GT( v.currentGain, cfg.duckedGain );
    EXPECT_LE( v.currentGain - cfg.duckedGain, cfg.slewPerSec * 0.1f + 1e-6f );
    for ( int i = 0; i < 20; ++i )
        MusicGain::stepMusicGain( v, 0.1, cfg );
    EXPECT_FLOAT_EQ( v.currentGain, cfg.victoryGain );
    EXPECT_FALSE( MusicGain::isMusicGainTransitioning( v, cfg ) );

    // Help music is never ducked by a voice; mute still wins.
    MusicGain::MusicGainState h {};
    h.inHelpMusic = true;
    h.voiceDuckRemaining = 1.0;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( h, cfg ), cfg.helpGain );
    h.muted = true;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( h, cfg ), 0.0f );

    // Pause ducking alone still leaves victory music at victoryGain.
    MusicGain::MusicGainState p {};
    p.inVictoryMusic = true;
    p.ducked = true;
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( p, cfg ), cfg.victoryGain );
}

TEST( MusicGainTest, NonFiniteVoiceDuckNeverTrapsTransitioning )
{
    const MusicGain::MusicGainConfig cfg {};
    for ( const double bad : { std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity() } )
    {
        MusicGain::MusicGainState st {};
        st.inVictoryMusic = true;
        st.currentGain = cfg.victoryGain;
        st.voiceDuckRemaining = bad;
        EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.victoryGain );
        EXPECT_FALSE( MusicGain::isMusicGainTransitioning( st, cfg ) );
        MusicGain::stepMusicGain( st, 0.1, cfg );
        EXPECT_DOUBLE_EQ( st.voiceDuckRemaining, 0.0 );
        EXPECT_FALSE( MusicGain::isMusicGainTransitioning( st, cfg ) );
    }
}

TEST( MusicGainTest, NonFiniteTempDuckIsSanitizedAndNeverSticks )
{
    const MusicGain::MusicGainConfig cfg {};
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    // NaN / +Inf / -Inf duck timers are reset to 0 by the next gain step and the music recovers.
    for ( const double bad : { nan, inf, -inf } )
    {
        MusicGain::MusicGainState st {};
        st.tempDuckRemaining = bad;
        st.voiceDuckRemaining = bad;
        st.currentGain = cfg.duckedGain;
        MusicGain::stepMusicGain( st, 0.1, cfg );
        EXPECT_DOUBLE_EQ( st.tempDuckRemaining, 0.0 );
        EXPECT_DOUBLE_EQ( st.voiceDuckRemaining, 0.0 );
        for ( int i = 0; i < 10; ++i )
            MusicGain::stepMusicGain( st, 0.1, cfg );
        EXPECT_FLOAT_EQ( st.currentGain, cfg.normalGain );
        EXPECT_FALSE( MusicGain::isMusicGainTransitioning( st, cfg ) );
    }

    // stepDuckTimers() sanitizes even with an invalid dt (nothing else to step).
    MusicGain::MusicGainState st {};
    st.tempDuckRemaining = nan;
    st.voiceDuckRemaining = inf;
    MusicGain::stepDuckTimers( st, nan, cfg );
    EXPECT_DOUBLE_EQ( st.tempDuckRemaining, 0.0 );
    EXPECT_DOUBLE_EQ( st.voiceDuckRemaining, 0.0 );
}

TEST( MusicGainTest, DuckTimersDecayWhileMusicIsStopped )
{
    // SoundManager::updateMusic() steps only the duck timers while no track plays: a siren duck
    // started right before stopMusic() must not make the next track start ducked.
    const MusicGain::MusicGainConfig cfg {};
    MusicGain::MusicGainState st {};
    st.tempDuckRemaining = 0.25;
    st.voiceDuckRemaining = 0.15;
    const float gainBefore = st.currentGain;

    MusicGain::stepDuckTimers( st, 0.1, cfg );
    EXPECT_NEAR( st.tempDuckRemaining, 0.15, 1e-9 );
    EXPECT_NEAR( st.voiceDuckRemaining, 0.05, 1e-9 );
    EXPECT_FLOAT_EQ( st.currentGain, gainBefore ); // no gain stepping without music

    // dt is clamped to maxDtSec like the gain step.
    MusicGain::stepDuckTimers( st, 5.0, cfg );
    EXPECT_NEAR( st.tempDuckRemaining, 0.05, 1e-9 );
    EXPECT_DOUBLE_EQ( st.voiceDuckRemaining, 0.0 );

    MusicGain::stepDuckTimers( st, 0.1, cfg );
    EXPECT_DOUBLE_EQ( st.tempDuckRemaining, 0.0 );
    EXPECT_DOUBLE_EQ( st.voiceDuckRemaining, 0.0 );

    // Next track: the target gain is the normal gain, not the ducked one.
    EXPECT_FLOAT_EQ( MusicGain::computeTargetMusicGain( st, cfg ), cfg.normalGain );

    // Invalid dt leaves finite timers untouched.
    st.tempDuckRemaining = 0.3;
    MusicGain::stepDuckTimers( st, -0.1, cfg );
    MusicGain::stepDuckTimers( st, 0.0, cfg );
    EXPECT_DOUBLE_EQ( st.tempDuckRemaining, 0.3 );
}
