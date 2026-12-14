// ut_BioCoreCurator: headless tests of the Stage 3 Curator bridge (src/Shapes/BioCuratorBridge.*)
// and of the bounded game modulators it drives (AiProtocols, StageDirector, robot paddle hints).
// Concurrency is exercised only through the bridge's public API (its own worker).
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <limits>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

#include "AiProtocols.hpp"
#include "BallPhysics.hpp"
#include "BioCore/BioCuratorBrain.hpp"
#include "BioCore/BioMath.hpp"
#include "BioCore/BionCodec.hpp"
#include "BioCuratorBridge.hpp"
#include "StageDirector.hpp"

using namespace BioCurator;

namespace {

namespace Phys = Shapes::Physics;

constexpr double kWaitTimeoutSec = 180.0;

std::string tempBrainPath(const char* name) {
    std::string dir = testing::TempDir();
    if (!dir.empty() && dir.back() != '/' && dir.back() != '\\') dir.push_back('/');
    return dir + "wxf_curator_" + name + ".bion";
}

void removeBrainFiles(const std::string& path) {
    for (const char* sfx : {"", ".bak", ".corrupt", ".tmp", ".bak.tmp"}) {
        static_cast<void>(BioCore::Bion::removeFile(path + sfx));
    }
}

std::vector<uint8_t> fileBytes(const std::string& path) {
    std::vector<uint8_t> bytes;
    static_cast<void>(BioCore::Bion::readFileBytes(path, bytes));
    return bytes;
}

bool waitFor(const std::function<bool()>& pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(kWaitTimeoutSec);
    while (!pred()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

InputSnapshot calmInput() {
    InputSnapshot in{};
    in.brickBreakRate = 2.0;
    in.resonanceNorm = 0.3;
    in.dryBouncePressure = 0.2;
    in.skillShotImpulse = 0.5;
    in.recordGapNorm = 0.4;
    in.stageIndex = 1;
    return in;
}

uint64_t savedTickCount(const std::string& path, BioCore::LoadStatus& status) {
    BioCore::BioCuratorBrain probe(kDefaultSeed);
    status = probe.loadValidated(path, kDefaultSeed);
    return probe.tickCount();
}

}  // namespace

// ------------------------------------------------------------------------------------------------
// Triple buffer: a burst of snapshots collapses to the newest one, flag bits are OR-accumulated.
// ------------------------------------------------------------------------------------------------
TEST(BioCuratorBridge, Bridge_DrainToLatest_NoBacklog) {
    EXPECT_TRUE(BioCuratorBridge::isAvailable());

    BioCuratorBridge bridge;
    EXPECT_FALSE(bridge.pollAdvice().active);   // never started: inactive advice

    for (uint32_t i = 0; i < 1000u; ++i) {
        InputSnapshot in{};
        in.brickBreakRate = static_cast<double>(i);
        in.stageIndex = i;
        const unsigned int reward = (i == 10u) ? 0x01u : 0u;
        const unsigned int punish = (i == 500u) ? 0x02u : 0u;
        const unsigned int cleared = (i == 900u) ? 0x04u : 0u;
        in.flags = static_cast<uint8_t>(reward | punish | cleared);
        bridge.publishInput(in);
    }
    bridge.raiseFlags(CURATOR_FLAG_LIFE_LOST);

    InputSnapshot out{};
    ASSERT_TRUE(bridge.drainInputForTest(out));
    EXPECT_EQ(out.brickBreakRate, 999.0);
    EXPECT_EQ(out.stageIndex, 999u);
    static_assert(CURATOR_FLAG_REWARD == 0x01u && CURATOR_FLAG_PUNISH == 0x02u && CURATOR_FLAG_STAGE_CLEARED == 0x04u,
                  "flag bit layout");
    EXPECT_EQ(out.flags, CURATOR_FLAG_REWARD | CURATOR_FLAG_PUNISH | CURATOR_FLAG_STAGE_CLEARED | CURATOR_FLAG_LIFE_LOST);

    // Nothing new: no backlog, the flags were consumed exactly once, the last snapshot is kept.
    EXPECT_FALSE(bridge.drainInputForTest(out));
    EXPECT_EQ(out.flags, 0u);
    EXPECT_EQ(out.brickBreakRate, 999.0);

    // Interleaved publish / drain always yields the newest snapshot.
    InputSnapshot a{};
    a.brickBreakRate = 1.0;
    bridge.publishInput(a);
    ASSERT_TRUE(bridge.drainInputForTest(out));
    EXPECT_EQ(out.brickBreakRate, 1.0);
    a.brickBreakRate = 2.0;
    bridge.publishInput(a);
    a.brickBreakRate = 3.0;
    bridge.publishInput(a);
    ASSERT_TRUE(bridge.drainInputForTest(out));
    EXPECT_EQ(out.brickBreakRate, 3.0);

    // Live worker: a long producer burst never blocks while the worker drains concurrently.
    BioCuratorBridge live;
    ASSERT_TRUE(live.start(BridgeConfig{}));
    for (uint32_t i = 0; i < 20000u; ++i) {
        InputSnapshot in = calmInput();
        in.flags = ((i % 997u) == 0u) ? uint8_t{CURATOR_FLAG_REWARD} : uint8_t{0};
        live.publishInput(in);
        if ((i % 64u) == 0u) static_cast<void>(live.pollAdvice());
    }
    EXPECT_FALSE(live.drainInputForTest(out));   // the worker owns the drain while running
    EXPECT_TRUE(waitFor([&] {
        live.publishInput(calmInput());
        return live.pollAdvice().tickCount >= 1u;
    }));
    live.stop();
    EXPECT_FALSE(live.isRunning());
}

// ------------------------------------------------------------------------------------------------
// Watchdog: Nominal -> Scaled (100 -> 50 -> 25) -> hysteresis recovery -> Cooldown -> Disabled.
// ------------------------------------------------------------------------------------------------
TEST(BioCuratorBridge, Watchdog_AllFourStates_AndHysteresis) {
    BioCuratorBridge b;
    ASSERT_TRUE(b.openForTest(BridgeConfig{}));
    const InputSnapshot in = calmInput();

    CuratorAdvice a = b.stepForTest(in, 50.0);
    EXPECT_TRUE(a.active);
    EXPECT_EQ(a.tier, WatchdogTier::Nominal);
    EXPECT_EQ(b.bioDurationMs(), 200.0);
    EXPECT_EQ(a.tickCount, 1u);
    EXPECT_GT(a.activeSynapses, 0u);

    // Single tick > 250 ms: scale down one level per tick to the 25 ms floor.
    const double expectedLevels[] = {100.0, 50.0, 25.0, 25.0};
    for (const double level : expectedLevels) {
        a = b.stepForTest(in, 300.0);
        EXPECT_TRUE(a.active);
        EXPECT_EQ(a.tier, WatchdogTier::Scaled);
        EXPECT_EQ(b.bioDurationMs(), level);
    }

    // Recovery: the EMA must stay below 80 ms for 10 consecutive ticks per step up.
    int ticks = 0;
    while (b.bioDurationMs() == 25.0 && ticks < 40) {
        a = b.stepForTest(in, 10.0);
        ++ticks;
    }
    EXPECT_GE(ticks, static_cast<int>(kRecoverTicks));
    EXPECT_EQ(b.bioDurationMs(), 50.0);
    for (unsigned int i = 1; i < kRecoverTicks; ++i) {
        b.stepForTest(in, 10.0);
        EXPECT_EQ(b.bioDurationMs(), 50.0) << "stepped up after only " << i << " ticks";
    }
    b.stepForTest(in, 10.0);
    EXPECT_EQ(b.bioDurationMs(), 100.0);
    for (unsigned int i = 0; i < kRecoverTicks; ++i) a = b.stepForTest(in, 10.0);
    EXPECT_EQ(b.bioDurationMs(), 200.0);
    EXPECT_EQ(a.tier, WatchdogTier::Nominal);
    EXPECT_TRUE(a.active);

    // Back to the floor, then sustained overrun (> 500 ms x 3 at 25 ms) trips Cooldown.
    auto driveToFloor = [&] {
        int guard = 0;
        while (b.bioDurationMs() != 25.0 && guard++ < 8) b.stepForTest(in, 300.0);
        ASSERT_EQ(b.bioDurationMs(), 25.0);
    };
    auto overrun = [&] {
        CuratorAdvice r{};
        for (unsigned int i = 0; i < kOverrunTicks; ++i) r = b.stepForTest(in, 600.0);
        return r;
    };
    driveToFloor();
    a = b.stepForTest(in, 600.0);
    a = b.stepForTest(in, 600.0);
    EXPECT_TRUE(a.active) << "two overruns must not trip yet";
    a = b.stepForTest(in, 600.0);
    EXPECT_FALSE(a.active);
    EXPECT_EQ(a.tier, WatchdogTier::Cooldown);
    EXPECT_EQ(b.cooldownTrips(), 1u);

    // Cooldown: no brain step until kCooldownMs have elapsed, then resume at the 25 ms floor.
    const uint64_t frozen = a.tickCount;
    for (int i = 0; i < 9; ++i) {
        a = b.stepForTest(in, kCooldownMs / 10.0);
        EXPECT_FALSE(a.active);
        EXPECT_EQ(a.tickCount, frozen);
    }
    a = b.stepForTest(in, kCooldownMs / 10.0);
    EXPECT_TRUE(a.active);
    EXPECT_EQ(a.tier, WatchdogTier::Scaled);
    EXPECT_EQ(b.bioDurationMs(), 25.0);
    EXPECT_EQ(a.tickCount, frozen + 1u);

    // Second trip, then the third latches Disabled for the session.
    a = overrun();
    EXPECT_EQ(a.tier, WatchdogTier::Cooldown);
    EXPECT_EQ(b.cooldownTrips(), 2u);
    a = b.stepForTest(in, kCooldownMs);
    EXPECT_TRUE(a.active);
    a = overrun();
    EXPECT_FALSE(a.active);
    EXPECT_EQ(a.tier, WatchdogTier::Disabled);
    EXPECT_EQ(b.cooldownTrips(), kMaxCooldownTrips);
    const uint64_t last = a.tickCount;
    for (int i = 0; i < 5; ++i) {
        a = b.stepForTest(in, kCooldownMs);
        EXPECT_FALSE(a.active);
        EXPECT_EQ(a.tier, WatchdogTier::Disabled);
        EXPECT_EQ(a.tickCount, last);
    }
    EXPECT_EQ(b.watchdogTier(), WatchdogTier::Disabled);
    b.stop();
}

// ------------------------------------------------------------------------------------------------
// Faults: a non-finite input is rejected before the step; a conservation error after the step
// latches numericalFault (no save), and resume requires a reset (reload of the last good file).
// ------------------------------------------------------------------------------------------------
TEST(BioCuratorBridge, Watchdog_ConservationAndNaNFault) {
    const InputSnapshot in = calmInput();

    // Non-finite observation: rejected, Cooldown, brain untouched.
    {
        BioCuratorBridge b;
        ASSERT_TRUE(b.openForTest(BridgeConfig{}));
        CuratorAdvice a = b.stepForTest(in, 20.0);
        ASSERT_TRUE(a.active);
        const uint64_t ticks = a.tickCount;
        InputSnapshot bad = in;
        bad.resonanceNorm = std::numeric_limits<double>::quiet_NaN();
        a = b.stepForTest(bad, 20.0);
        EXPECT_FALSE(a.active);
        EXPECT_EQ(a.tier, WatchdogTier::Cooldown);
        EXPECT_EQ(a.tickCount, ticks);
        EXPECT_FALSE(b.numericalFault());
        bad = in;
        bad.breachImpulse = std::numeric_limits<double>::infinity();
        a = b.stepForTest(bad, kCooldownMs);   // resumes, then rejects the infinite input again
        EXPECT_FALSE(a.active);
        EXPECT_EQ(b.cooldownTrips(), 2u);
        a = b.stepForTest(in, kCooldownMs);
        EXPECT_TRUE(a.active);
        EXPECT_EQ(a.tickCount, ticks + 1u);
        EXPECT_EQ(b.bioDurationMs(), 25.0);
    }

    // Conservation fault with persistence.
    const std::string path = tempBrainPath("fault");
    removeBrainFiles(path);
    {
        BridgeConfig cfg{};
        cfg.brainPath = path;
        BioCuratorBridge b;
        ASSERT_TRUE(b.openForTest(cfg));
        EXPECT_EQ(b.loadStatus(), BrainLoadStatus::ResetToDefault);
        CuratorAdvice a = b.stepForTest(in, 20.0);
        ASSERT_TRUE(a.active);
        ASSERT_TRUE(b.consolidateForTest(true));
        const std::vector<uint8_t> good = fileBytes(path);
        ASSERT_FALSE(good.empty());
        BioCore::LoadStatus st = BioCore::LoadStatus::ResetToDefault;
        const uint64_t savedTicks = savedTickCount(path, st);
        EXPECT_EQ(st, BioCore::LoadStatus::LoadedV15);

        a = b.stepForTest(in, 20.0);
        ASSERT_TRUE(a.active);
        b.injectConservationFaultForTest(1e-6);
        a = b.stepForTest(in, 20.0);
        EXPECT_FALSE(a.active);
        EXPECT_EQ(a.tier, WatchdogTier::Cooldown);
        EXPECT_TRUE(b.numericalFault());
        const uint64_t faultedTicks = a.tickCount;

        // The faulted state is never written.
        EXPECT_FALSE(b.consolidateForTest(true));
        EXPECT_EQ(fileBytes(path), good);

        // Resume: reset + reload of the last good file (not a continuation of the faulted state).
        a = b.stepForTest(in, kCooldownMs);
        EXPECT_TRUE(a.active);
        EXPECT_FALSE(b.numericalFault());
        EXPECT_EQ(a.tickCount, savedTicks + 1u);
        EXPECT_LT(a.tickCount, faultedTicks + 1u);

        // A repeated numerical fault latches Disabled; stop() then saves nothing.
        b.injectConservationFaultForTest(1e-6);
        a = b.stepForTest(in, 20.0);
        EXPECT_FALSE(a.active);
        EXPECT_EQ(a.tier, WatchdogTier::Disabled);
        EXPECT_TRUE(b.numericalFault());
        const uint32_t saves = b.completedSaves();
        b.stop();
        b.stop();
        EXPECT_EQ(b.completedSaves(), saves);
        EXPECT_EQ(fileBytes(path), good);
    }
    removeBrainFiles(path);
}

// ------------------------------------------------------------------------------------------------
// CPU overload (Cooldown / Disabled without a numerical fault): the heavy consolidateStep is
// skipped, but the session's learning is still saved on request and by stop().
// ------------------------------------------------------------------------------------------------
TEST(BioCuratorBridge, Overload_SkipsConsolidation_ButShutdownStillSaves) {
    const InputSnapshot in = calmInput();
    InputSnapshot bad = in;
    bad.resonanceNorm = std::numeric_limits<double>::quiet_NaN();

    // Cooldown: consolidation skipped; an explicit save request still writes the brain.
    const std::string path = tempBrainPath("overload_cooldown");
    removeBrainFiles(path);
    {
        BridgeConfig cfg{};
        cfg.brainPath = path;
        BioCuratorBridge b;
        ASSERT_TRUE(b.openForTest(cfg));
        CuratorAdvice a = b.stepForTest(in, 20.0);
        ASSERT_TRUE(a.active);
        a = b.stepForTest(bad, 20.0);
        ASSERT_EQ(a.tier, WatchdogTier::Cooldown);
        ASSERT_FALSE(b.numericalFault());

        const uint32_t consolidations = b.completedConsolidations();
        EXPECT_FALSE(b.consolidateForTest(false));
        EXPECT_EQ(b.completedConsolidations(), consolidations);
        EXPECT_TRUE(b.consolidateForTest(true));
        EXPECT_EQ(b.completedConsolidations(), consolidations);
        EXPECT_EQ(b.completedSaves(), 1u);

        const uint32_t saves = b.completedSaves();
        b.stop();
        EXPECT_EQ(b.completedSaves(), saves + 1u);   // final save, consolidation skipped
        EXPECT_EQ(b.completedConsolidations(), consolidations);
    }
    {
        BioCore::LoadStatus st = BioCore::LoadStatus::ResetToDefault;
        EXPECT_GE(savedTickCount(path, st), 1u);
        EXPECT_EQ(st, BioCore::LoadStatus::LoadedV15);
    }
    removeBrainFiles(path);

    // Disabled (third trip): no consolidation, stop() still saves the valid learned state.
    const std::string pathDisabled = tempBrainPath("overload_disabled");
    removeBrainFiles(pathDisabled);
    {
        BridgeConfig cfg{};
        cfg.brainPath = pathDisabled;
        BioCuratorBridge b;
        ASSERT_TRUE(b.openForTest(cfg));
        CuratorAdvice a = b.stepForTest(in, 20.0);
        ASSERT_TRUE(a.active);
        a = b.stepForTest(bad, 20.0);
        a = b.stepForTest(bad, kCooldownMs);
        a = b.stepForTest(bad, kCooldownMs);
        ASSERT_EQ(a.tier, WatchdogTier::Disabled);
        ASSERT_FALSE(b.numericalFault());

        const uint32_t consolidations = b.completedConsolidations();
        EXPECT_FALSE(b.consolidateForTest(false));
        EXPECT_EQ(b.completedConsolidations(), consolidations);
        EXPECT_EQ(b.completedSaves(), 0u);

        b.stop();
        EXPECT_EQ(b.completedSaves(), 1u);
        EXPECT_EQ(b.completedConsolidations(), consolidations);
    }
    {
        BioCore::LoadStatus st = BioCore::LoadStatus::ResetToDefault;
        EXPECT_GE(savedTickCount(pathDisabled, st), 1u);
        EXPECT_EQ(st, BioCore::LoadStatus::LoadedV15);
    }
    removeBrainFiles(pathDisabled);

    // A numerical fault still forbids every save, overload or not.
    const std::string pathFault = tempBrainPath("overload_fault");
    removeBrainFiles(pathFault);
    {
        BridgeConfig cfg{};
        cfg.brainPath = pathFault;
        BioCuratorBridge b;
        ASSERT_TRUE(b.openForTest(cfg));
        ASSERT_TRUE(b.stepForTest(in, 20.0).active);
        b.injectConservationFaultForTest(1e-6);
        const CuratorAdvice a = b.stepForTest(in, 20.0);
        ASSERT_EQ(a.tier, WatchdogTier::Cooldown);
        ASSERT_TRUE(b.numericalFault());
        EXPECT_FALSE(b.consolidateForTest(true));
        b.stop();
        EXPECT_EQ(b.completedSaves(), 0u);
        EXPECT_TRUE(fileBytes(pathFault).empty());
    }
    removeBrainFiles(pathFault);
}

// ------------------------------------------------------------------------------------------------
// Bounded modulators and the bit-identical fallback of an inactive advice.
// ------------------------------------------------------------------------------------------------
TEST(BioCuratorBridge, Modulators_BoundedAndNeutralFallback) {
    using AiProtocols::ProtocolKind;
    const CuratorAdvice off{};
    EXPECT_FALSE(off.active);
    EXPECT_EQ(off.protocolBias, ProtocolBias::Neutral);
    EXPECT_EQ(off.robotTactic, RobotTacticHint::Hold);
    EXPECT_EQ(off.stagePressureBias, 0.0f);
    EXPECT_FALSE(off.triggerSlowMoSalience);
    EXPECT_FLOAT_EQ(off.ballSpeedScale, 1.0f);

    // 1. AiProtocols.
    for (const std::size_t balls : {std::size_t{1}, std::size_t{2}, AiProtocols::kMaxBalls}) {
        for (const unsigned int incidents : {0u, 1u, 2u, 5u}) {
            unsigned int base[5] = {}, stab[5] = {}, esc[5] = {};
            for (unsigned int r = 0; r < 200u; ++r) {
                const ProtocolKind k3 = AiProtocols::selectNextProtocol(balls, incidents, r);
                EXPECT_EQ(AiProtocols::selectNextProtocolWithBias(balls, incidents, r, 0), k3);
                EXPECT_EQ(AiProtocols::selectNextProtocolWithBias(balls, incidents, r, static_cast<int8_t>(off.protocolBias)), k3);
                if (r >= 100u) continue;
                ++base[static_cast<int>(k3)];
                ++stab[static_cast<int>(AiProtocols::selectNextProtocolWithBias(balls, incidents, r, -1))];
                ++esc[static_cast<int>(AiProtocols::selectNextProtocolWithBias(balls, incidents, r, 1))];
                // Out-of-range bias values act like their sign.
                EXPECT_EQ(AiProtocols::selectNextProtocolWithBias(balls, incidents, r, -7),
                          AiProtocols::selectNextProtocolWithBias(balls, incidents, r, -1));
                EXPECT_EQ(AiProtocols::selectNextProtocolWithBias(balls, incidents, r, 9),
                          AiProtocols::selectNextProtocolWithBias(balls, incidents, r, 1));
            }
            const AiProtocols::ProtocolWeights w = AiProtocols::baseProtocolWeights(balls, incidents);
            EXPECT_EQ(base[static_cast<int>(ProtocolKind::Split)], w.split);
            EXPECT_EQ(base[static_cast<int>(ProtocolKind::OverheatPierce)], w.overheat);
            EXPECT_EQ(base[static_cast<int>(ProtocolKind::MagLock)], w.magLock);
            EXPECT_EQ(base[static_cast<int>(ProtocolKind::LimiterOff)], w.limiter);
            const int mag = static_cast<int>(ProtocolKind::MagLock);
            EXPECT_EQ(stab[mag], base[mag] + AiProtocols::kProtocolBiasShiftPct);
            EXPECT_EQ(esc[mag], base[mag] - AiProtocols::kProtocolBiasShiftPct);
            for (const ProtocolKind k : {ProtocolKind::Split, ProtocolKind::OverheatPierce, ProtocolKind::LimiterOff}) {
                const int i = static_cast<int>(k);
                EXPECT_LE(stab[i], base[i]);
                EXPECT_GE(esc[i], base[i]);
            }
            EXPECT_EQ(stab[0] + esc[0], 0u);   // never ProtocolKind::None
            if (balls >= AiProtocols::kMaxBalls) {
                EXPECT_EQ(stab[static_cast<int>(ProtocolKind::Split)], 0u);
                EXPECT_EQ(esc[static_cast<int>(ProtocolKind::Split)], 0u);
            }
        }
    }

    // 2. StageDirector profile: +/-10% capsule speed, Mag-Lock -/+1 s within [5, 12] s.
    for (unsigned short s = 0; s <= 12; ++s) {
        const StageDirector::StageProfile p = StageDirector::profileForStage(s);
        for (const float neutral : {0.0f, off.stagePressureBias, std::numeric_limits<float>::quiet_NaN()}) {
            const StageDirector::StageProfile q = StageDirector::profileForStage(s, neutral);
            EXPECT_EQ(q.startSpeedBonusPx, p.startSpeedBonusPx);
            EXPECT_EQ(q.levelStartMaxSpeed, p.levelStartMaxSpeed);
            EXPECT_EQ(q.capsuleFallScale, p.capsuleFallScale);
            EXPECT_EQ(q.magLockDurationSec, p.magLockDurationSec);
        }
        for (const float bias : {-5.0f, -1.0f, -0.5f, 0.25f, 1.0f, 3.0f}) {
            const float clamped = std::fmax(-1.0f, std::fmin(1.0f, bias));
            const StageDirector::StageProfile q = StageDirector::profileForStage(s, bias);
            EXPECT_EQ(q.startSpeedBonusPx, p.startSpeedBonusPx);
            EXPECT_EQ(q.levelStartMaxSpeed, p.levelStartMaxSpeed);
            EXPECT_FLOAT_EQ(q.capsuleFallScale, p.capsuleFallScale * (1.0f + 0.10f * clamped));
            EXPECT_LE(std::fabs(q.capsuleFallScale / p.capsuleFallScale - 1.0f), 0.10f + 1e-6f);
            EXPECT_GE(q.magLockDurationSec, StageDirector::kMagLockMinSec);
            EXPECT_LE(q.magLockDurationSec, StageDirector::kMagLockMaxSec);
            EXPECT_FLOAT_EQ(q.magLockDurationSec, std::fmax(5.0f, std::fmin(12.0f, p.magLockDurationSec - clamped)));
        }
    }

    // 3. HIGH-SPEED CAPTURE: salience only adds a capture at resonance x4 or more.
    for (const bool rec : {false, true}) {
        for (const bool chain : {false, true}) {
            for (unsigned int res = 1; res <= 8u; ++res) {
                const bool base = StageDirector::shouldTriggerHighSpeedCapture(rec, chain, res);
                EXPECT_EQ(StageDirector::shouldTriggerHighSpeedCapture(rec, chain, res, false), base);
                EXPECT_EQ(StageDirector::shouldTriggerHighSpeedCapture(rec, chain, res, off.triggerSlowMoSalience), base);
                EXPECT_EQ(StageDirector::shouldTriggerHighSpeedCapture(rec, chain, res, true),
                          base || res >= StageDirector::kBioSalienceMinResonance);
            }
        }
    }
    EXPECT_FALSE(StageDirector::shouldTriggerHighSpeedCapture(false, false, 3u, true));
    EXPECT_TRUE(StageDirector::shouldTriggerHighSpeedCapture(false, false, 4u, true));

    // 4. Robot paddle hints.
    Phys::ArenaConfig cfg{};
    Phys::BallState ball{};
    ball.radius = 8.0f;
    ball.center = {400.0f, 300.0f};
    ball.vel = {90.0f, -260.0f};
    const Phys::Aabb paddle{350.0f, 20.0f, 100.0f, 16.0f};
    std::vector<Phys::BrickItem> bricks;
    for (int i = 0; i < 6; ++i) {
        bricks.push_back(Phys::BrickItem{Phys::Aabb{60.0f + 120.0f * static_cast<float>(i), 520.0f, 60.0f, 20.0f}, true, 1});
    }
    const float def = Phys::computeRobotTargetX(ball, paddle, bricks, cfg, 0);
    EXPECT_EQ(Phys::computeRobotTargetX(ball, paddle, bricks, cfg, 0, 0.0f, -1.0f), def);

    const float halfW = 0.5f * paddle.w;
    const float landX = Phys::predictBallLandingX(ball, paddle.top() + ball.radius, cfg);
    const float aimed = Phys::computeRobotTargetX(ball, paddle, bricks, cfg, 0, 0.30f, -1.0f);
    EXPECT_NE(aimed, def);
    EXPECT_LE(std::fabs(aimed - landX), 0.80f * halfW + 1e-3f);   // still catches the ball
    EXPECT_EQ(Phys::computeRobotTargetX(ball, paddle, bricks, cfg, 0, 5.0f, -1.0f), aimed);   // clamped
    const float narrowed = Phys::computeRobotTargetX(ball, paddle, bricks, cfg, 0, -0.30f, -1.0f);
    EXPECT_LE(std::fabs(narrowed - landX), std::fabs(def - landX) + 1e-3f);

    // Red Priority: some brick column must move the target; every target still catches the ball.
    bool moved = false;
    for (const auto& br : bricks) {
        const float t = Phys::computeRobotTargetX(ball, paddle, bricks, cfg, 0, 0.0f, br.box.center().x);
        EXPECT_LE(std::fabs(t - landX), 0.80f * halfW + 1e-3f);
        moved = moved || (t != def);
    }
    EXPECT_TRUE(moved);

    // Dry-bounce anti-loop steering has priority: hints are ignored.
    for (const unsigned int dry : {1u, 2u, 3u}) {
        const float d = Phys::computeRobotTargetX(ball, paddle, bricks, cfg, dry);
        EXPECT_EQ(Phys::computeRobotTargetX(ball, paddle, bricks, cfg, dry, 0.30f, bricks[0].box.center().x), d);
    }

    // updateRobotPaddle: defaulted hint parameters are bit-identical to the old signature.
    Phys::PaddleState p1{};
    p1.box = paddle;
    Phys::PaddleState p2 = p1;
    Phys::updateRobotPaddle(p1, ball, bricks, 1.0f / 120.0f, cfg, 0, true);
    Phys::updateRobotPaddle(p2, ball, bricks, 1.0f / 120.0f, cfg, 0, true, 0.0f, -1.0f);
    EXPECT_EQ(p1.box.x, p2.box.x);
    EXPECT_EQ(p1.speed, p2.speed);
}

// ------------------------------------------------------------------------------------------------
// Bio-AI Flow-State ball speed scale: bounded, neutral whenever the advice is inactive.
// ------------------------------------------------------------------------------------------------
TEST(BioCuratorBridge, BallSpeedScale_BoundedAndInactiveNeutral) {
    static_assert(std::is_trivially_copyable_v<CuratorAdvice>, "CuratorAdvice must stay trivially copyable");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    // Pure target: neutral inputs give exactly 1, every input combination stays in bounds.
    EXPECT_FLOAT_EQ(computeTargetBallSpeedScale(0.0f, 0, 0.5f, 0.5f, 0.0f), 1.0f);
    EXPECT_FLOAT_EQ(computeTargetBallSpeedScale(nan, 0, nan, nan, nan), 1.0f);
    EXPECT_FLOAT_EQ(computeTargetBallSpeedScale(1.0f, 1, 1.0f, 0.0f, 0.0f), kBallSpeedScaleMax);
    EXPECT_FLOAT_EQ(computeTargetBallSpeedScale(-1.0f, -1, 0.0f, 1.0f, 1.0f), kBallSpeedScaleMin);
    EXPECT_FLOAT_EQ(computeTargetBallSpeedScale(0.0f, 0, 0.5f, 0.5f, 1.0f), kBallSpeedScaleMin);   // 0.74 -> floor
    const float values[] = {-inf, -5.0f, -1.0f, -0.4f, 0.0f, 0.3f, 0.5f, 1.0f, 7.0f, inf, nan};
    for (const float p : values) {
        for (const int vote : {-9, -1, 0, 1, 9}) {
            for (const float da : values) {
                for (const float ecb : values) {
                    for (const float relief : values) {
                        const float v = computeTargetBallSpeedScale(p, vote, da, ecb, relief);
                        ASSERT_TRUE(std::isfinite(v));
                        ASSERT_GE(v, kBallSpeedScaleMin);
                        ASSERT_LE(v, kBallSpeedScaleMax);
                    }
                }
            }
        }
    }

    // Active advice stays in bounds; Cooldown (NaN observation fault) publishes exactly 1.
    BioCuratorBridge b;
    ASSERT_TRUE(b.openForTest(BridgeConfig{}));
    InputSnapshot in = calmInput();
    for (int i = 0; i < 10; ++i) {
        const CuratorAdvice a = b.stepForTest(in, 20.0);
        ASSERT_TRUE(a.active);
        EXPECT_GE(a.ballSpeedScale, kBallSpeedScaleMin);
        EXPECT_LE(a.ballSpeedScale, kBallSpeedScaleMax);
    }
    InputSnapshot bad = in;
    bad.brickBreakRate = std::numeric_limits<double>::quiet_NaN();
    CuratorAdvice a = b.stepForTest(bad, 20.0);
    EXPECT_FALSE(a.active);
    EXPECT_EQ(a.tier, WatchdogTier::Cooldown);
    EXPECT_FLOAT_EQ(a.ballSpeedScale, 1.0f);
    a = b.stepForTest(in, 20.0);   // still cooling down
    EXPECT_FLOAT_EQ(a.ballSpeedScale, 1.0f);
    // After the cooldown the speed control restarts from neutral (no stale latch).
    a = b.stepForTest(in, kCooldownMs);
    ASSERT_TRUE(a.active);
    EXPECT_EQ(b.struggleReliefForTest(), 0.0f);
    EXPECT_NEAR(a.ballSpeedScale, 1.0f, 0.05f);

    // Disabled: a repeated numerical fault latches the bridge off; the advice stays neutral.
    b.injectConservationFaultForTest(1e-6);
    a = b.stepForTest(in, 20.0);
    EXPECT_FALSE(a.active);
    EXPECT_FLOAT_EQ(a.ballSpeedScale, 1.0f);
    a = b.stepForTest(in, kCooldownMs);
    b.injectConservationFaultForTest(1e-6);
    a = b.stepForTest(in, 20.0);
    EXPECT_FALSE(a.active);
    EXPECT_FLOAT_EQ(a.ballSpeedScale, 1.0f);

    // A bridge that was never opened (and the stub build) is neutral as well.
    BioCuratorBridge idle;
    EXPECT_FLOAT_EQ(idle.pollAdvice().ballSpeedScale, 1.0f);
    EXPECT_FLOAT_EQ(idle.stepForTest(in, 20.0).ballSpeedScale, 1.0f);
}

// ------------------------------------------------------------------------------------------------
// The life-lost relief latch is held through pause / countdown ticks (no fresh input) and decays
// only during active play, where rewards then bring the speed back up smoothly.
// ------------------------------------------------------------------------------------------------
TEST(BioCuratorBridge, BallSpeedScale_LifeLostReliefSurvivesPauseAndRecovers) {
    BioCuratorBridge b;
    ASSERT_TRUE(b.openForTest(BridgeConfig{}));
    InputSnapshot in = calmInput();
    CuratorAdvice a{};
    for (int i = 0; i < 5; ++i) a = b.stepForTest(in, 20.0);
    ASSERT_TRUE(a.active);
    const float before = a.ballSpeedScale;

    // Three breaches in a row (Life 1 -> 3 on a hard bunker): the latch saturates.
    InputSnapshot breach = in;
    breach.breachImpulse = 1.0;
    breach.flags = CURATOR_FLAG_LIFE_LOST | CURATOR_FLAG_PUNISH;
    for (int i = 0; i < 3; ++i) a = b.stepForTest(breach, 20.0, false);
    EXPECT_FLOAT_EQ(b.struggleReliefForTest(), 1.0f);

    // 20 idle ticks (4 s of NEWROUND / countdown, no fresh snapshot): relief does not decay.
    for (int i = 0; i < 20; ++i) {
        a = b.stepForTest(in, 20.0, false);
        ASSERT_TRUE(a.active);
        EXPECT_FLOAT_EQ(b.struggleReliefForTest(), 1.0f);
    }
    EXPECT_LT(a.ballSpeedScale, 0.90f);
    EXPECT_LT(a.ballSpeedScale, before);
    const float relieved = a.ballSpeedScale;

    // Active play with rewards: relief decays monotonically, the scale recovers smoothly.
    InputSnapshot good = in;
    good.flags = CURATOR_FLAG_REWARD;
    float prevRelief = b.struggleReliefForTest();
    float prevScale = relieved;
    for (int i = 0; i < 40; ++i) {
        a = b.stepForTest((i % 5 == 0) ? good : in, 20.0, true);
        ASSERT_TRUE(a.active);
        const float relief = b.struggleReliefForTest();
        EXPECT_LE(relief, prevRelief);
        // Bounded per-tick change: the EMA never jumps (upward alpha ~0.15 per 200 ms).
        EXPECT_LE(std::fabs(a.ballSpeedScale - prevScale), 0.16f * (kBallSpeedScaleMax - kBallSpeedScaleMin) + 1e-4f);
        prevRelief = relief;
        prevScale = a.ballSpeedScale;
    }
    EXPECT_LT(b.struggleReliefForTest(), 0.05f);
    EXPECT_GT(a.ballSpeedScale, relieved + 0.08f);

    // Pure latch rules.
    EXPECT_FLOAT_EQ(latchStruggleRelief(0.0f, CURATOR_FLAG_LIFE_LOST), 0.45f);
    EXPECT_FLOAT_EQ(latchStruggleRelief(0.8f, CURATOR_FLAG_LIFE_LOST), 1.0f);
    EXPECT_FLOAT_EQ(latchStruggleRelief(0.8f, CURATOR_FLAG_REWARD), 0.4f);
    EXPECT_FLOAT_EQ(latchStruggleRelief(0.8f, CURATOR_FLAG_STAGE_CLEARED), 0.2f);
    EXPECT_FLOAT_EQ(latchStruggleRelief(std::numeric_limits<float>::quiet_NaN(), 0u), 0.0f);
    EXPECT_FLOAT_EQ(decayStruggleRelief(0.5f, 0.0), 0.5f);
    EXPECT_NEAR(decayStruggleRelief(1.0f, 30000.0), std::exp(-1.0f), 1e-6f);
}

// ------------------------------------------------------------------------------------------------
// Pause / NEWROUND: the worker re-feeds the last snapshot; its breach and skill-shot impulses must
// fade on the game's schedule instead of staying at 1.0 while the player waits.
// ------------------------------------------------------------------------------------------------
TEST(BioCuratorBridge, StaleSnapshotImpulsesFadeWhileWaiting) {
    InputSnapshot s{};
    s.breachImpulse = 1.0;
    s.skillShotImpulse = 1.0;
    s.brickBreakRate = 4.0;
    decayStaleImpulses(s, 200.0);
    EXPECT_NEAR(s.breachImpulse, 1.0 - 0.2 / kBreachImpulseDecaySec, 1e-12);
    EXPECT_NEAR(s.skillShotImpulse, 1.0 - 0.2 / kSkillShotImpulseDecaySec, 1e-12);
    EXPECT_DOUBLE_EQ(s.brickBreakRate, 4.0);
    for (int i = 0; i < 15; ++i) decayStaleImpulses(s, 200.0);  // 3.2 s in total
    EXPECT_DOUBLE_EQ(s.breachImpulse, 0.0);
    EXPECT_DOUBLE_EQ(s.skillShotImpulse, 0.0);
    InputSnapshot bad{};
    bad.breachImpulse = std::numeric_limits<double>::quiet_NaN();
    bad.skillShotImpulse = 0.5;
    decayStaleImpulses(bad, 100.0);
    EXPECT_DOUBLE_EQ(bad.breachImpulse, 0.0);
    decayStaleImpulses(bad, std::numeric_limits<double>::quiet_NaN());
    decayStaleImpulses(bad, -50.0);
    EXPECT_NEAR(bad.skillShotImpulse, 0.45, 1e-12);

    // Bridge level: a breach snapshot followed by 4 s of stale ticks stays active and keeps the
    // relief latch frozen (no decay without fresh play) while the held impulses fade.
    BioCuratorBridge b;
    ASSERT_TRUE(b.openForTest(BridgeConfig{}));
    InputSnapshot in = calmInput();
    for (int i = 0; i < 5; ++i) b.stepForTest(in, 20.0);
    InputSnapshot breach = in;
    breach.breachImpulse = 1.0;
    breach.flags = CURATOR_FLAG_LIFE_LOST | CURATOR_FLAG_PUNISH;
    CuratorAdvice a = b.stepForTest(breach, 20.0, true);
    ASSERT_TRUE(a.active);
    const float latched = b.struggleReliefForTest();
    EXPECT_NEAR(latched, 0.45f, 0.01f);
    InputSnapshot idle = breach;  // a caller re-passing the stale breach: only its flags count
    idle.flags = 0u;
    for (int i = 0; i < 20; ++i) {
        a = b.stepForTest(idle, 200.0, false);
        ASSERT_TRUE(a.active);
    }
    EXPECT_FLOAT_EQ(b.struggleReliefForTest(), latched);

}

// ------------------------------------------------------------------------------------------------
// The asymmetric EMA and the relief decay depend on biological time only: one Nominal 200 ms
// tick equals four Scaled 50 ms ticks.
// ------------------------------------------------------------------------------------------------
TEST(BioCuratorBridge, BallSpeedScale_WatchdogScaledTimeInvariance) {
    for (const float target : {kBallSpeedScaleMin, 0.85f, 1.05f, kBallSpeedScaleMax}) {
        float nominal = 1.0f;
        float scaled = 1.0f;
        for (int tick = 0; tick < 30; ++tick) {
            nominal = smoothBallSpeedScale(nominal, target, 200.0);
            for (int q = 0; q < 4; ++q) scaled = smoothBallSpeedScale(scaled, target, 50.0);
            EXPECT_NEAR(nominal, scaled, 2e-5f) << "target " << target << " tick " << tick;
        }
        EXPECT_NEAR(nominal, target, 1e-3f);
    }
    // Asymmetry: fast down (alpha ~0.35 per 200 ms), slow up (alpha ~0.15 per 200 ms).
    EXPECT_NEAR(smoothBallSpeedScale(1.0f, 0.9f, 200.0), 1.0f - 0.1f * (1.0f - std::exp(-200.0f / 460.0f)), 1e-6f);
    EXPECT_NEAR(smoothBallSpeedScale(0.9f, 1.0f, 200.0), 0.9f + 0.1f * (1.0f - std::exp(-200.0f / 1230.0f)), 1e-6f);
    EXPECT_NEAR(1.0f - std::exp(-200.0f / 460.0f), 0.35f, 0.01f);
    EXPECT_NEAR(1.0f - std::exp(-200.0f / 1230.0f), 0.15f, 0.01f);
    // Guards.
    EXPECT_FLOAT_EQ(smoothBallSpeedScale(0.9f, 1.0f, 0.0), 0.9f);
    EXPECT_FLOAT_EQ(smoothBallSpeedScale(std::numeric_limits<float>::quiet_NaN(), 1.0f, 200.0), 1.0f);
    EXPECT_FLOAT_EQ(smoothBallSpeedScale(1.0f, std::numeric_limits<float>::infinity(), 200.0), 1.0f);

    float r200 = 1.0f;
    float r50 = 1.0f;
    for (int i = 0; i < 50; ++i) {
        r200 = decayStruggleRelief(r200, 200.0);
        for (int q = 0; q < 4; ++q) r50 = decayStruggleRelief(r50, 50.0);
    }
    EXPECT_NEAR(r200, r50, 1e-5f);
    EXPECT_NEAR(r200, std::exp(-10000.0f / 30000.0f), 1e-4f);

    // Through the bridge: a Scaled tier (bioDurationMs 100 / 50 / 25) still publishes a bounded scale.
    BioCuratorBridge b;
    ASSERT_TRUE(b.openForTest(BridgeConfig{}));
    const InputSnapshot in = calmInput();
    CuratorAdvice a = b.stepForTest(in, kSingleTickLimitMs + 50.0);   // over budget -> scales down
    a = b.stepForTest(in, 20.0);
    ASSERT_TRUE(a.active);
    EXPECT_EQ(a.tier, WatchdogTier::Scaled);
    EXPECT_LT(b.bioDurationMs(), 200.0);
    EXPECT_GE(a.ballSpeedScale, kBallSpeedScaleMin);
    EXPECT_LE(a.ballSpeedScale, kBallSpeedScaleMax);
}

// ------------------------------------------------------------------------------------------------
// Worker lifecycle and .bion persistence (v15 reload, backup recovery restored by the bridge).
// ------------------------------------------------------------------------------------------------
TEST(BioCuratorBridge, AsyncWorker_LifecycleAndPersistence) {
    const std::string path = tempBrainPath("async");
    removeBrainFiles(path);
    BridgeConfig cfg{};
    cfg.brainPath = path;

    // 1. First session: fresh brain, ticks, consolidation + save, idempotent stop with final save.
    {
        BioCuratorBridge b;
        ASSERT_TRUE(b.start(cfg));
        EXPECT_TRUE(b.isRunning());
        EXPECT_FALSE(b.start(cfg));
        ASSERT_TRUE(waitFor([&] { return b.startupComplete(); }));
        EXPECT_EQ(b.loadStatus(), BrainLoadStatus::ResetToDefault);
        ASSERT_TRUE(waitFor([&] {
            b.publishInput(calmInput());
            return b.pollAdvice().tickCount >= 2u;
        }));
        b.raiseFlags(CURATOR_FLAG_STAGE_CLEARED | CURATOR_FLAG_REWARD);
        b.requestConsolidation(true);
        ASSERT_TRUE(waitFor([&] { return b.completedSaves() >= 1u; }));
        EXPECT_GE(b.completedConsolidations(), 1u);
        EXPECT_TRUE(BioCore::Bion::fileExists(path));
        b.stop();
        b.stop();
        EXPECT_FALSE(b.isRunning());
        EXPECT_FALSE(b.pollAdvice().active);
        EXPECT_GE(b.completedSaves(), 2u);   // the final save on stop
    }
    BioCore::LoadStatus st = BioCore::LoadStatus::ResetToDefault;
    const uint64_t savedTicks = savedTickCount(path, st);
    EXPECT_EQ(st, BioCore::LoadStatus::LoadedV15);
    EXPECT_GE(savedTicks, 2u);

    // 2. Restart with the same path: v15 load, the tick count continues from the saved state.
    {
        BioCuratorBridge b;
        ASSERT_TRUE(b.start(cfg));
        ASSERT_TRUE(waitFor([&] { return b.startupComplete(); }));
        EXPECT_EQ(b.loadStatus(), BrainLoadStatus::LoadedV15);
        ASSERT_TRUE(waitFor([&] {
            b.publishInput(calmInput());
            return b.pollAdvice().tickCount >= savedTicks + 1u;
        }));
        b.stop();
    }
    ASSERT_TRUE(BioCore::Bion::fileExists(path + ".bak"));

    // 3. Corrupt primary: the bridge recovers from <path>.bak and restores the primary file.
    {
        std::FILE* f = std::fopen(path.c_str(), "wb");
        ASSERT_NE(f, nullptr);
        const char junk[] = "not a bion image";
        EXPECT_EQ(std::fwrite(junk, 1, sizeof(junk), f), sizeof(junk));
        EXPECT_EQ(std::fclose(f), 0);

        BioCuratorBridge b;
        ASSERT_TRUE(b.openForTest(cfg));   // the worker's startup, run synchronously
        EXPECT_EQ(b.loadStatus(), BrainLoadStatus::RecoveredFromBackup);
        EXPECT_EQ(b.completedSaves(), 1u);
        EXPECT_TRUE(BioCore::Bion::fileExists(path + ".corrupt"));
        BioCore::LoadStatus restored = BioCore::LoadStatus::ResetToDefault;
        static_cast<void>(savedTickCount(path, restored));
        EXPECT_EQ(restored, BioCore::LoadStatus::LoadedV15);
        b.stop();   // no tick ran: no final save
        EXPECT_EQ(b.completedSaves(), 1u);
    }
    removeBrainFiles(path);
}

// ------------------------------------------------------------------------------------------------
// Stage 2 polish: v14 migration keeps the axonal delay of unchanged slots and enforces Dale's law;
// a failed .corrupt quarantine still falls back cleanly to <path>.bak.
// ------------------------------------------------------------------------------------------------
TEST(BioCoreStage2Polish, MigrateV14_DelayAndDale) {
    using BioCore::BioCuratorBrain;
    BioCuratorBrain a(kDefaultSeed);
    a.stepSync(BioCore::kCuratorTick_ms, BioCore::CuratorInput{});
    const BioCore::SynapseHotCSR& SA = a.engine().synapses();
    uint32_t exc = BioCore::kCuratorMaxSynapses;
    for (uint32_t s = 0; s < BioCore::kCuratorMaxSynapses && exc == BioCore::kCuratorMaxSynapses; ++s) {
        if (SA.syn_enabled[s] != 0u && SA.nt[s] != BioCore::NT_GABA) exc = s;
    }
    ASSERT_LT(exc, BioCore::kCuratorMaxSynapses);
    uint32_t inhNeuron = BioCore::kCuratorNeurons;
    for (uint32_t n = 0; n < BioCore::kCuratorNeurons && inhNeuron == BioCore::kCuratorNeurons; ++n) {
        if (a.isInhibitory(n)) inhNeuron = n;
    }
    ASSERT_LT(inhNeuron, BioCore::kCuratorNeurons);

    // Same endpoints, new valid delay: the migrated slot takes it.
    BioCore::Bion::BionDocument doc = a.exportDocument();
    const float newDelay = (doc.synapses[exc].delay == 3.0f) ? 2.5f : 3.0f;
    doc.synapses[exc].delay = newDelay;
    std::vector<uint8_t> v14;
    ASSERT_EQ(BioCore::Bion::encode(doc, v14), BioCore::Bion::Status::Ok);
    BioCuratorBrain m(7);
    BioCore::LoadStatus st = BioCore::LoadStatus::ResetToDefault;
    ASSERT_TRUE(m.decodeImage(v14.data(), v14.size(), st));
    EXPECT_EQ(st, BioCore::LoadStatus::MigratedV14);
    const BioCore::SynapseHotCSR& SM = m.engine().synapses();
    EXPECT_EQ(SM.delay_ms[exc], static_cast<double>(newDelay));
    EXPECT_EQ(SM.delay_ticks[exc], static_cast<int64_t>(std::llround(static_cast<double>(newDelay) / m.engine().dtFast())));
    const BioCore::CuratorStepResult r = m.stepSync(BioCore::kCuratorTick_ms, BioCore::CuratorInput{});
    EXPECT_LE(r.max_conservation_err, kConservationLimit);

    // Dale's law: an excitatory slot driven by an inhibitory neuron is rejected, state untouched.
    std::vector<uint8_t> before;
    ASSERT_TRUE(m.encodeImage(before));
    doc = a.exportDocument();
    doc.synapses[exc].pre_segment = a.preSegment(inhNeuron);
    ASSERT_EQ(BioCore::Bion::encode(doc, v14), BioCore::Bion::Status::Ok);
    EXPECT_FALSE(m.decodeImage(v14.data(), v14.size(), st));
    std::vector<uint8_t> after;
    ASSERT_TRUE(m.encodeImage(after));
    EXPECT_EQ(after, before);
}

TEST(BioCoreStage2Polish, QuarantineFailure_FallsBackToBackup) {
    namespace fs = std::filesystem;
    using BioCore::BioCuratorBrain;
    const std::string path = tempBrainPath("quarantine");
    removeBrainFiles(path);
    std::error_code ec;
    fs::remove_all(fs::path(path + ".corrupt"), ec);

    BioCuratorBrain b(kDefaultSeed);
    b.stepSync(BioCore::kCuratorTick_ms, BioCore::CuratorInput{});
    ASSERT_TRUE(b.saveAtomic(path));
    b.stepSync(BioCore::kCuratorTick_ms, BioCore::CuratorInput{});
    ASSERT_TRUE(b.saveAtomic(path));   // first image -> <path>.bak
    const std::vector<uint8_t> bak = fileBytes(path + ".bak");
    ASSERT_FALSE(bak.empty());

    // Corrupt primary, and a non-empty directory where the quarantine rename would go.
    {
        std::FILE* f = std::fopen(path.c_str(), "wb");
        ASSERT_NE(f, nullptr);
        const char junk[] = "corrupt";
        EXPECT_EQ(std::fwrite(junk, 1, sizeof(junk), f), sizeof(junk));
        EXPECT_EQ(std::fclose(f), 0);
    }
    ASSERT_TRUE(fs::create_directories(fs::path(path + ".corrupt") / "keep"));

    BioCuratorBrain c(1);
    EXPECT_EQ(c.loadValidated(path, kDefaultSeed), BioCore::LoadStatus::RecoveredFromBackup);
    EXPECT_FALSE(BioCore::Bion::fileExists(path));   // removed instead of quarantined
    EXPECT_EQ(fileBytes(path + ".bak"), bak);        // the backup is only read
    EXPECT_EQ(c.tickCount(), 1u);

    fs::remove_all(fs::path(path + ".corrupt"), ec);
    removeBrainFiles(path);
}

// ------------------------------------------------------------------------------------------------
// Bare file name (--biocore-brain brain.bion): saved next to the current working directory and
// reloaded from there, with the CWD restored afterwards.
// ------------------------------------------------------------------------------------------------
namespace {

class ScopedCurrentDir {
public:
    explicit ScopedCurrentDir(const std::filesystem::path& dir) : saved_(std::filesystem::current_path()) {
        std::filesystem::current_path(dir);
    }
    ~ScopedCurrentDir() {
        std::error_code ec;
        std::filesystem::current_path(saved_, ec);
    }
    ScopedCurrentDir(const ScopedCurrentDir&) = delete;
    ScopedCurrentDir& operator=(const ScopedCurrentDir&) = delete;

private:
    std::filesystem::path saved_;
};

}  // namespace

TEST(BioCuratorBridge, BareFileName_SavesAndReloadsInCurrentDir) {
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(testing::TempDir()) / "wxf_curator_bare_cwd";
    std::filesystem::remove_all(dir, ec);
    ASSERT_TRUE(std::filesystem::create_directories(dir, ec)) << ec.message();
    const std::string name = "bare_smoke.bion";
    {
        ScopedCurrentDir cwd(dir);
        BridgeConfig cfg{};
        cfg.brainPath = name;   // no directory part
        {
            BioCuratorBridge b;
            ASSERT_TRUE(b.openForTest(cfg));
            EXPECT_EQ(b.loadStatus(), BrainLoadStatus::ResetToDefault);
            EXPECT_TRUE(b.stepForTest(calmInput(), 50.0).active);
            ASSERT_TRUE(b.consolidateForTest(true));
            EXPECT_EQ(b.completedSaves(), 1u);
            b.stop();
        }
        EXPECT_TRUE(std::filesystem::exists(dir / name));
        BioCore::LoadStatus st = BioCore::LoadStatus::ResetToDefault;
        EXPECT_GE(savedTickCount(name, st), 1u);
        EXPECT_EQ(st, BioCore::LoadStatus::LoadedV15);
        BioCuratorBridge again;
        ASSERT_TRUE(again.openForTest(cfg));
        EXPECT_EQ(again.loadStatus(), BrainLoadStatus::LoadedV15);
        again.stop();
    }
    std::filesystem::remove_all(dir, ec);
}

// ------------------------------------------------------------------------------------------------
// Bio-AI Level Architect genome: finite, inside [0, 1], signed by the learned state, and shaped by
// experience (a skilled, rewarded player escalates; a breached, punished one opens the fortress).
// ------------------------------------------------------------------------------------------------
namespace {

InputSnapshot skilledInput() {
    InputSnapshot in{};
    in.brickBreakRate = 9.0;
    in.resonanceNorm = 0.9;
    in.dryBouncePressure = 0.0;
    in.breachImpulse = 0.0;
    in.skillShotImpulse = 1.0;
    in.recordGapNorm = 0.05;
    in.stageIndex = 2;
    return in;
}

InputSnapshot strugglingInput() {
    InputSnapshot in{};
    in.brickBreakRate = 0.3;
    in.resonanceNorm = 0.0;
    in.dryBouncePressure = 0.9;
    in.breachImpulse = 1.0;
    in.skillShotImpulse = 0.0;
    in.recordGapNorm = 0.9;
    in.stageIndex = 2;
    return in;
}

LevelGenome trainedGenome(const InputSnapshot& base, uint8_t flags) {
    BioCuratorBridge b;
    BridgeConfig cfg{};
    EXPECT_TRUE(b.openForTest(cfg));
    CuratorAdvice a{};
    for (int t = 0; t < 40; ++t) {
        InputSnapshot in = base;
        in.flags = flags;
        a = b.stepForTest(in, 20.0);
        EXPECT_TRUE(a.active);
    }
    EXPECT_TRUE(b.consolidateForTest(false));
    for (int t = 0; t < 2; ++t) a = b.stepForTest(base, 20.0);
    EXPECT_TRUE(a.active);
    b.stop();
    return a.levelGenome;
}

void expectGenomeInRange(const LevelGenome& g) {
    const float axes[] = {g.density, g.armorRatio, g.redClusterRatio, g.purpleRatio,
                          g.yellowRatio, g.tunnelOpenness, g.archetypeBias};
    for (const float v : axes) {
        EXPECT_TRUE(std::isfinite(v));
        EXPECT_GE(v, 0.0f);
        EXPECT_LE(v, 1.0f);
    }
    EXPECT_NE(g.neuralSignature, 0u);
}

}  // namespace

TEST(BioCuratorBridge, LevelGenome_FiniteAndAdaptsToExperience) {
    const LevelGenome neutral{};
    EXPECT_EQ(neutral.neuralSignature, 0u);
    EXPECT_FLOAT_EQ(neutral.density, 0.5f);
    EXPECT_FLOAT_EQ(CuratorAdvice{}.levelGenome.tunnelOpenness, 0.5f);

    const LevelGenome skilled = trainedGenome(skilledInput(), CURATOR_FLAG_REWARD);
    const LevelGenome struggling = trainedGenome(strugglingInput(), CURATOR_FLAG_PUNISH | CURATOR_FLAG_LIFE_LOST);
    expectGenomeInRange(skilled);
    expectGenomeInRange(struggling);

    EXPECT_GT(skilled.armorRatio, struggling.armorRatio);
    EXPECT_GT(skilled.density, struggling.density);
    EXPECT_GT(struggling.tunnelOpenness, skilled.tunnelOpenness);
    EXPECT_GT(struggling.yellowRatio, skilled.yellowRatio);
    EXPECT_NE(skilled.neuralSignature, struggling.neuralSignature);

    // Deterministic: the same experience gives the same genome and signature.
    const LevelGenome again = trainedGenome(skilledInput(), CURATOR_FLAG_REWARD);
    EXPECT_EQ(again.neuralSignature, skilled.neuralSignature);
    EXPECT_FLOAT_EQ(again.armorRatio, skilled.armorRatio);
}

// ------------------------------------------------------------------------------------------------
// Scaled (25 ms) tier on a slow 2-core CPU: the life-lost relief decays on 30 s of WALL time (not
// 8 x 30 s), stays frozen without fresh input, is released quickly by x4+ / skill-shot streaks, and
// the Flow speed scale rebounds above 1.0 with a dominant modulator while still at the 25 ms floor.
// ------------------------------------------------------------------------------------------------
namespace {

// Keeps the watchdog at the 25 ms floor: EMA CPU cost between the 80 ms recovery threshold and
// the 160 ms budget, never above the 250 ms single-tick limit.
constexpr double kScaledCostMs = 120.0;

// Confident play: x7 resonance chain (resonanceNorm = (7 - 1) / 7), a fresh skill shot, no breach.
InputSnapshot streakInput() {
    InputSnapshot in{};
    in.brickBreakRate = 8.0;
    in.resonanceNorm = 6.0 / 7.0;
    in.dryBouncePressure = 0.0;
    in.breachImpulse = 0.0;
    in.skillShotImpulse = 0.9;
    in.recordGapNorm = 0.2;
    in.stageIndex = 2;
    return in;
}

}  // namespace

TEST(BioCuratorBridge, Scaled25ms_WallTimeReliefAndPositiveRebound) {
    // Pure streak rules: x4+ (3 / 7) or a skill shot > 0.6, never with a breach / LIFE_LOST / PUNISH.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    EXPECT_FALSE(isPositiveStreak(calmInput()));   // x2-ish resonance 0.3, skill shot 0.5
    InputSnapshot s = calmInput();
    s.resonanceNorm = 3.0 / 7.0;   // x4
    EXPECT_TRUE(isPositiveStreak(s));
    s.resonanceNorm = 2.0 / 7.0;   // x3
    EXPECT_FALSE(isPositiveStreak(s));
    s.skillShotImpulse = 0.61;
    EXPECT_TRUE(isPositiveStreak(s));
    s.breachImpulse = 0.2;
    EXPECT_FALSE(isPositiveStreak(s));
    s.breachImpulse = nan;
    EXPECT_FALSE(isPositiveStreak(s));
    s = streakInput();
    EXPECT_TRUE(isPositiveStreak(s));
    s.flags = CURATOR_FLAG_REWARD;
    EXPECT_TRUE(isPositiveStreak(s));
    s.flags = CURATOR_FLAG_LIFE_LOST;
    EXPECT_FALSE(isPositiveStreak(s));
    s.flags = CURATOR_FLAG_PUNISH;
    EXPECT_FALSE(isPositiveStreak(s));
    s = streakInput();
    s.resonanceNorm = nan;
    s.skillShotImpulse = nan;
    EXPECT_FALSE(isPositiveStreak(s));
    // Any non-finite observation is rejected, even one that would otherwise pass its threshold.
    const double inf = std::numeric_limits<double>::infinity();
    s = streakInput();
    s.breachImpulse = -inf;
    EXPECT_FALSE(isPositiveStreak(s));
    s = streakInput();
    s.resonanceNorm = inf;
    EXPECT_FALSE(isPositiveStreak(s));
    s.resonanceNorm = -inf;
    EXPECT_FALSE(isPositiveStreak(s));
    s = streakInput();
    s.skillShotImpulse = inf;
    EXPECT_FALSE(isPositiveStreak(s));
    s.resonanceNorm = 0.0;
    EXPECT_FALSE(isPositiveStreak(s));   // the skill shot alone would qualify
    s.skillShotImpulse = 0.9;
    EXPECT_TRUE(isPositiveStreak(s));
    EXPECT_NEAR(erodeStreakRelief(1.0f, 200.0), 0.72f, 0.005f);
    EXPECT_NEAR(erodeStreakRelief(0.8f, 200.0), 0.8f * std::exp(-200.0f / static_cast<float>(kStreakReliefTauMs)), 1e-6f);
    EXPECT_FLOAT_EQ(erodeStreakRelief(0.5f, 0.0), 0.5f);
    EXPECT_FLOAT_EQ(erodeStreakRelief(0.5f, nan), 0.5f);
    EXPECT_FLOAT_EQ(erodeStreakRelief(std::numeric_limits<float>::quiet_NaN(), 200.0), 0.0f);

    BioCuratorBridge b;
    ASSERT_TRUE(b.openForTest(BridgeConfig{}));
    const InputSnapshot calm = calmInput();
    CuratorAdvice a{};
    for (int i = 0; i < 3; ++i) a = b.stepForTest(calm, kSingleTickLimitMs + 50.0);   // 100 -> 50 -> 25 ms
    ASSERT_EQ(b.bioDurationMs(), 25.0);
    auto stepScaled = [&](const InputSnapshot& in, bool fresh) {
        const CuratorAdvice r = b.stepForTest(in, kScaledCostMs, fresh);
        EXPECT_TRUE(r.active);
        EXPECT_EQ(r.tier, WatchdogTier::Scaled);
        EXPECT_EQ(b.bioDurationMs(), 25.0);
        EXPECT_GE(r.ballSpeedScale, kBallSpeedScaleMin);
        EXPECT_LE(r.ballSpeedScale, kBallSpeedScaleMax);
        return r;
    };
    for (int i = 0; i < 10; ++i) a = stepScaled(calm, true);

    // Three lives lost during NEWROUND (no fresh snapshot): the latch saturates, the speed drops.
    InputSnapshot lost = calm;
    lost.breachImpulse = 1.0;
    lost.flags = CURATOR_FLAG_LIFE_LOST | CURATOR_FLAG_PUNISH;
    for (int i = 0; i < 3; ++i) a = stepScaled(lost, false);
    EXPECT_FLOAT_EQ(b.struggleReliefForTest(), 1.0f);
    // Pause / countdown at the 25 ms floor: frozen, whatever the number of ticks.
    for (int i = 0; i < 12; ++i) {
        a = stepScaled(calm, false);
        EXPECT_FLOAT_EQ(b.struggleReliefForTest(), 1.0f);
    }
    EXPECT_LT(a.ballSpeedScale, 0.90f);

    // Calm fresh play (no streak): 30 s wall-time decay, 200 ms of wall time per 25 ms tick.
    const float r0 = b.struggleReliefForTest();
    constexpr int kCalmTicks = 25;   // 5 s of wall time
    for (int i = 0; i < kCalmTicks; ++i) a = stepScaled(calm, true);
    const float wallDecayed = r0 * std::exp(-static_cast<float>(kCalmTicks * kTickPeriodMs) / 30000.0f);
    const float bioDecayed = r0 * std::exp(-static_cast<float>(kCalmTicks * 25.0) / 30000.0f);
    EXPECT_NEAR(b.struggleReliefForTest(), wallDecayed, 1e-4f);
    EXPECT_LT(b.struggleReliefForTest(), bioDecayed - 0.1f) << "relief decays on the 8x stretched biological clock";
    std::printf("[curator] Scaled 25 ms: relief after %d s of calm play %.4f (wall-time tau 30 s: %.4f, bio-time: %.4f)\n",
                static_cast<int>(kCalmTicks * kTickPeriodMs / 1000.0), b.struggleReliefForTest(), wallDecayed, bioDecayed);

    // x7 / skill-shot streak: x0.72 per 200 ms tick on top of the 30 s decay.
    const float before = b.struggleReliefForTest();
    a = stepScaled(streakInput(), true);
    EXPECT_NEAR(b.struggleReliefForTest(),
                before * std::exp(-static_cast<float>(kTickPeriodMs) / 30000.0f) *
                    std::exp(-static_cast<float>(kTickPeriodMs / kStreakReliefTauMs)),
                1e-4f);
    int streakTicks = 1;
    while (b.struggleReliefForTest() >= 0.05f && streakTicks < 40) {
        a = stepScaled(streakInput(), true);
        ++streakTicks;
    }
    EXPECT_LE(streakTicks, 12) << "the streak must release the relief within ~2.5 s";
    // A breach in flight stops the erosion; a fresh skill shot at low resonance resumes it.
    a = stepScaled(lost, false);
    const float relatched = b.struggleReliefForTest();
    InputSnapshot breachy = streakInput();
    breachy.breachImpulse = 0.5;
    a = stepScaled(breachy, true);
    EXPECT_NEAR(b.struggleReliefForTest(), relatched * std::exp(-static_cast<float>(kTickPeriodMs) / 30000.0f), 1e-5f);
    InputSnapshot skill = calm;
    skill.resonanceNorm = 0.0;
    skill.skillShotImpulse = 0.9;
    const float preSkill = b.struggleReliefForTest();
    a = stepScaled(skill, true);
    EXPECT_LT(b.struggleReliefForTest(), 0.75f * preSkill);
    while (b.struggleReliefForTest() >= 0.05f && streakTicks < 80) {
        a = stepScaled(streakInput(), true);
        ++streakTicks;
    }
    EXPECT_LT(b.struggleReliefForTest(), 0.05f);

    // Hot streak still at the 25 ms floor: the speed scale rebounds above 1.0 with a dominant modulator.
    constexpr int kHotTicks = 75;   // 15 s of wall time, 1.875 s of biological time
    float peak = 0.0f;
    int reboundAt = -1, above = 0, dominant = 0;
    for (int i = 0; i < kHotTicks; ++i) {
        a = stepScaled(streakInput(), true);
        const bool rebound = a.ballSpeedScale > 1.0f && a.dominantModulator != ModulatorHint::None;
        if (rebound && reboundAt < 0) reboundAt = i;
        above += a.ballSpeedScale > 1.0f ? 1 : 0;
        dominant += a.dominantModulator != ModulatorHint::None ? 1 : 0;
        peak = (std::max)(peak, a.ballSpeedScale);
    }
    std::printf("[curator] Scaled 25 ms rebound: first > 1.0 with a dominant modulator after %d streak ticks; peak ballSpeedScale "
                "%.3f, %d / %d ticks above 1.0, %d with a dominant modulator\n",
                reboundAt + 1, peak, above, kHotTicks, dominant);
    EXPECT_GE(reboundAt, 0) << "no Flow rebound above 1.0 with a dominant modulator in the Scaled tier";
    EXPECT_GT(peak, 1.02f);
    EXPECT_LE(peak, kBallSpeedScaleMax);
    EXPECT_GT(above, kHotTicks / 3);
    EXPECT_EQ(a.tier, WatchdogTier::Scaled);
    EXPECT_EQ(b.bioDurationMs(), 25.0);
    b.stop();
}

// ------------------------------------------------------------------------------------------------
// Tier 2 deterministic fuzzer (BioCore::BioRng): 50,000 iterations of the speed-control state
// machine (fresh / stale ticks, one-shot flags, streak bursts, wall-time jitter, NaN / Inf), with the
// real bridge (Nominal <-> Scaled <-> Cooldown) and representative brain sub-steps interleaved.
// ------------------------------------------------------------------------------------------------
TEST(BioCuratorBridge, Fuzz_50kSteps_NoNaN_Bounded_Conserved) {
    constexpr int kSteps = 50000;
    constexpr int kBridgeEvery = 400;   // 125 real bridge ticks
    constexpr int kBrainEvery = 200;    // 250 brain sub-steps
    constexpr uint32_t kConsolidateEvery = 25;   // brain sub-steps between offline consolidations
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    BioCore::BioRng rng(0xF022A5EEDull);
    const auto uni = [&rng] { return rng.nextUniform01(); };
    const auto pick = [&uni](double lo, double hi) { return lo + (hi - lo) * uni(); };
    // Mostly in range, sometimes out of range, rarely non-finite (per-mille rate `bad`).
    const auto wild = [&](double lo, double hi, double bad) {
        const double u = uni();
        if (u < bad) return nan;
        if (u < 2.0 * bad) return (u < 1.5 * bad) ? inf : -inf;
        if (u < 0.05) return pick(lo - 2.0, hi + 2.0);
        return pick(lo, hi);
    };
    const auto snapshot = [&](double bad) {
        InputSnapshot in{};
        in.brickBreakRate = wild(0.0, 20.0, bad);
        in.resonanceNorm = wild(0.0, 1.0, bad);
        in.dryBouncePressure = wild(0.0, 1.0, bad);
        in.breachImpulse = uni() < 0.2 ? wild(0.0, 1.0, bad) : 0.0;
        in.skillShotImpulse = wild(0.0, 1.0, bad);
        in.recordGapNorm = wild(0.0, 1.0, bad);
        in.stageIndex = static_cast<uint32_t>(uni() * 14.0);
        uint32_t flags = 0;
        for (uint32_t bit = 0; bit < 4u; ++bit) flags |= (uni() < 0.04) ? (1u << bit) : 0u;
        in.flags = static_cast<uint8_t>(flags);
        if (uni() < 0.15) {   // streak burst: x4+ chain or a fresh skill shot, no breach
            in.resonanceNorm = pick(kStreakResonanceMin, 1.0);
            in.skillShotImpulse = pick(0.0, 1.0);
            in.breachImpulse = 0.0;
        }
        return in;
    };
    const auto expectGenome = [](const LevelGenome& g) {
        const float axes[] = {g.density, g.armorRatio, g.redClusterRatio, g.purpleRatio,
                              g.yellowRatio, g.tunnelOpenness, g.archetypeBias};
        for (const float v : axes) {
            ASSERT_TRUE(std::isfinite(v));
            ASSERT_GE(v, 0.0f);
            ASSERT_LE(v, 1.0f);
        }
    };

    float relief = 0.0f;
    float smoothed = kBallSpeedScaleNeutral;
    uint32_t streaks = 0;
    BioCuratorBridge bridge;
    ASSERT_TRUE(bridge.openForTest(BridgeConfig{}));
    std::array<uint32_t, 4> tiers{};
    uint32_t reopened = 0, bridgeTicks = 0, brainSteps = 0, consolidations = 0, longCalls = 0, idleCalls = 0;
    BioCore::BioCuratorBrain brain(0xF022ull);
    // Brain call durations: mostly the scaled tiers' 0.05 .. 25 ms, sometimes a duration too short for
    // one fast step (0, NaN, 0.02 ms), an odd one (2.53 ms), or a recovery / long call (50 .. 300 ms).
    const double subMs[] = {0.05, 0.5, 2.5, 5.0, 12.5, 25.0};
    const auto brainCallMs = [&]() {
        const double u = uni();
        if (u < 0.02) return 300.0;
        if (u < 0.04) return 200.0;
        if (u < 0.08) return 50.0;
        if (u < 0.12) return 0.0;
        if (u < 0.16) return nan;
        if (u < 0.20) return 0.02;
        if (u < 0.24) return 2.53;
        return subMs[static_cast<std::size_t>(uni() * 6.0) % 6u];
    };
    constexpr uint32_t kPoolSlots = BioCore::kCuratorInitialSynapses + BioCore::kCuratorSpareExc + BioCore::kCuratorSpareInh;
    const auto t0 = std::chrono::steady_clock::now();

    for (int i = 0; i < kSteps; ++i) {
        const InputSnapshot in = snapshot(0.01);
        const bool fresh = uni() < 0.8;
        double wallMs = pick(kMinYieldMs, 2.0 * kTickPeriodMs);
        const double jitter = uni();
        if (jitter < 0.005) wallMs = nan;
        if (jitter >= 0.005 && jitter < 0.01) wallMs = -wallMs;

        // 1. Pure speed control, exactly as the worker runs it.
        relief = latchStruggleRelief(relief, in.flags);
        if (fresh) {
            relief = decayStruggleRelief(relief, wallMs);
            if (isPositiveStreak(in)) {
                relief = erodeStreakRelief(relief, wallMs);
                ++streaks;
            }
        }
        ASSERT_TRUE(std::isfinite(relief)) << "step " << i;
        ASSERT_GE(relief, 0.0f);
        ASSERT_LE(relief, 1.0f);
        const int vote = static_cast<int>(uni() * 5.0) - 2;
        const float target = computeTargetBallSpeedScale(static_cast<float>(wild(-1.0, 1.0, 0.01)), vote,
                                                         static_cast<float>(wild(0.0, 1.0, 0.01)),
                                                         static_cast<float>(wild(0.0, 1.0, 0.01)), relief);
        ASSERT_TRUE(std::isfinite(target));
        ASSERT_GE(target, kBallSpeedScaleMin);
        ASSERT_LE(target, kBallSpeedScaleMax);
        smoothed = smoothBallSpeedScale(smoothed, target, wallMs);
        ASSERT_TRUE(std::isfinite(smoothed)) << "step " << i;
        ASSERT_GE(smoothed, kBallSpeedScaleMin);
        ASSERT_LE(smoothed, kBallSpeedScaleMax);
        InputSnapshot stale = in;
        decayStaleImpulses(stale, wallMs);
        if (std::isfinite(wallMs) && wallMs > 0.0) {
            ASSERT_TRUE(std::isfinite(stale.breachImpulse));
            ASSERT_TRUE(std::isfinite(stale.skillShotImpulse));
            ASSERT_GE(stale.breachImpulse, 0.0);
            ASSERT_GE(stale.skillShotImpulse, 0.0);
        }

        // 2. The real bridge: Nominal <-> Scaled <-> Cooldown transitions, NaN / Inf observations.
        if (i % kBridgeEvery == 0) {
            const double u = uni();
            double cost = kScaledCostMs;                    // hold the tier
            if (u < 0.40) cost = kSingleTickLimitMs + 50.0;  // scale down
            if (u >= 0.75 && u < 0.85) cost = 10.0;         // recover toward Nominal
            if (u >= 0.85 && u < 0.93) cost = kOverrunMs + 100.0;   // overrun at the floor -> Cooldown
            if (u >= 0.93) cost = kCooldownMs / 2.0;       // count a Cooldown down
            const double v = uni();
            if (v < 0.03) cost = nan;                       // a broken clock reading
            if (v >= 0.03 && v < 0.06) cost = -1.0;
            const CuratorAdvice a = bridge.stepForTest(snapshot(0.004), cost, fresh);
            ++bridgeTicks;
            ++tiers[static_cast<std::size_t>(a.tier)];
            ASSERT_FALSE(bridge.numericalFault()) << "conservation fault at bridge tick " << bridgeTicks;
            ASSERT_TRUE(std::isfinite(a.ballSpeedScale));
            ASSERT_GE(a.ballSpeedScale, kBallSpeedScaleMin);
            ASSERT_LE(a.ballSpeedScale, kBallSpeedScaleMax);
            ASSERT_TRUE(std::isfinite(a.stagePressureBias));
            ASSERT_GE(a.stagePressureBias, -1.0f);
            ASSERT_LE(a.stagePressureBias, 1.0f);
            expectGenome(a.levelGenome);
            const float r = bridge.struggleReliefForTest();
            ASSERT_TRUE(std::isfinite(r));
            ASSERT_GE(r, 0.0f);
            ASSERT_LE(r, 1.0f);
            if (!a.active) {
                ASSERT_EQ(a.ballSpeedScale, kBallSpeedScaleNeutral);
                ASSERT_EQ(a.levelGenome.neuralSignature, 0u);
            }
            if (bridge.watchdogTier() == WatchdogTier::Disabled) {   // a new session keeps fuzzing
                ASSERT_TRUE(bridge.openForTest(BridgeConfig{}));
                ++reopened;
            }
        }

        // 3. Representative brain sub-steps (0.05 .. 25 ms), raw observations incl. NaN / Inf.
        if (i % kBrainEvery == 0) {
            BioCore::CuratorInput ci{};
            ci.brick_break_rate = in.brickBreakRate;
            ci.resonance_norm = in.resonanceNorm;
            ci.dry_bounce_pressure = in.dryBouncePressure;
            ci.breach_impulse = in.breachImpulse;
            ci.skill_shot_impulse = in.skillShotImpulse;
            ci.record_gap_norm = in.recordGapNorm;
            ci.stage_index = in.stageIndex;
            ci.flags = in.flags;
            std::array<double, BioCore::kCuratorFlagBits> hold0{};
            for (uint32_t bit = 0; bit < BioCore::kCuratorFlagBits; ++bit) hold0[bit] = brain.flagHoldMs(bit);
            const uint64_t fast0 = brain.engine().fastStepCounter();
            const double callMs = brainCallMs();
            const BioCore::CuratorStepResult r = brain.stepSync(callMs, ci);
            ++brainSteps;
            longCalls += callMs > BioCore::kCuratorTick_ms ? 1u : 0u;
            if (brain.engine().fastStepCounter() == fast0) {   // no step taken: the holds are only (re)armed
                ++idleCalls;
                for (uint32_t bit = 0; bit < BioCore::kCuratorFlagBits; ++bit) {
                    const double want = (ci.flags & (1u << bit)) != 0u ? BioCore::kCuratorFlagHold_ms : hold0[bit];
                    ASSERT_EQ(brain.flagHoldMs(bit), want) << "brain step " << brainSteps << " (" << callMs << " ms) bit " << bit;
                }
            }
            ASSERT_TRUE(std::isfinite(r.mean_firing_rate_hz) && std::isfinite(r.synchrony_index) &&
                        std::isfinite(r.stage_pressure_bias) && std::isfinite(r.da_level) && std::isfinite(r.serotonin_level) &&
                        std::isfinite(r.ecb_level) && std::isfinite(r.ne_level));
            ASSERT_GE(r.stage_pressure_bias, -1.0);
            ASSERT_LE(r.stage_pressure_bias, 1.0);
            ASSERT_GE(r.synchrony_index, 0.0);
            ASSERT_LE(r.synchrony_index, 1.0);
            ASSERT_LE(r.max_conservation_err, 1e-9);
            ASSERT_LE(brain.conservationErrorNow(), 1e-9) << "brain step " << brainSteps;
            ASSERT_LE(brain.readoutWindowMs(), BioCore::kCuratorTick_ms);
            for (uint32_t bit = 0; bit < BioCore::kCuratorFlagBits; ++bit) {
                ASSERT_GE(brain.flagHoldMs(bit), 0.0);
                ASSERT_LE(brain.flagHoldMs(bit), BioCore::kCuratorFlagHold_ms);
            }
            // Offline consolidation (tagging / capture, pruning, sprouting) between play sessions.
            if (brainSteps % kConsolidateEvery == 0u) {
                const BioCore::ConsolidationStats cs = brain.consolidateStep(pick(1000.0, 30000.0));
                ++consolidations;
                ASSERT_EQ(cs.active_synapses, brain.activeSynapses());
                ASSERT_LE(brain.activeSynapses(), BioCore::kCuratorMaxSynapses);
                ASSERT_EQ(brain.activeSynapses() + brain.freeExcitatorySlots() + brain.freeInhibitorySlots(), kPoolSlots)
                    << "synapse pool leak after consolidation " << consolidations;
                ASSERT_LE(brain.conservationErrorNow(), 1e-9) << "after consolidation " << consolidations;
                ASSERT_LE(brain.worstConservationError(), 1e-9);
            }
        }
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("[curator] fuzz: %d steps in %.0f ms, %u streak ticks, %u bridge ticks (Nominal %u / Scaled %u / Cooldown %u / "
                "Disabled %u, %u re-opened), %u brain calls (%u > 200 ms, %u without a step), %u consolidations "
                "(%zu active synapses), worst conservation %.3e\n",
                kSteps, ms, streaks, bridgeTicks, tiers[0], tiers[1], tiers[2], tiers[3], reopened, brainSteps, longCalls, idleCalls,
                consolidations, brain.activeSynapses(), brain.worstConservationError());
    EXPECT_GT(streaks, 1000u);
    EXPECT_GT(tiers[static_cast<std::size_t>(WatchdogTier::Nominal)], 0u);
    EXPECT_GT(tiers[static_cast<std::size_t>(WatchdogTier::Scaled)], 0u);
    EXPECT_GT(tiers[static_cast<std::size_t>(WatchdogTier::Cooldown)], 0u);
    EXPECT_GT(longCalls, 0u);
    EXPECT_GT(idleCalls, 0u);
    EXPECT_GE(consolidations, 5u);
    EXPECT_LE(brain.worstConservationError(), 1e-9);
    bridge.stop();
}
