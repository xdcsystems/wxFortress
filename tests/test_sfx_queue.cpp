#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <gtest/gtest.h>

#include "SfxQueue.hpp"

using SfxQueue::Event;
using SfxQueue::Kind;
using SfxQueue::Queue;

namespace
{
    // Deterministic SplitMix64 (same sequence on every platform and compiler).
    struct SplitMix64
    {
        std::uint64_t state;

        std::uint64_t next() noexcept
        {
            std::uint64_t z = ( state += 0x9E3779B97F4A7C15ull );
            z = ( z ^ ( z >> 30 ) ) * 0xBF58476D1CE4E5B9ull;
            z = ( z ^ ( z >> 27 ) ) * 0x94D049BB133111EBull;
            return z ^ ( z >> 31 );
        }

        std::uint32_t below( std::uint32_t bound ) noexcept
        {
            return static_cast<std::uint32_t>( next() % bound );
        }
    };

    constexpr std::size_t kKindCount = static_cast<std::size_t>( Kind::Count );
    constexpr std::array<Kind, kKindCount> kAllKinds {
        { Kind::DestroyBrick, Kind::PaddlePing, Kind::WallPong, Kind::ArmorHit, Kind::MagRelease }
    };
} // namespace

TEST( SfxQueueTest, StartsEmptyAndEmptyDrainDeliversNothing )
{
    Queue q {};
    EXPECT_TRUE( q.empty() );
    EXPECT_FALSE( q.full() );
    EXPECT_EQ( q.size(), 0u );
    EXPECT_EQ( q.droppedCount(), 0u );
    EXPECT_EQ( Queue::capacity(), SfxQueue::kCapacity );

    std::size_t calls = 0u;
    EXPECT_EQ( q.drain( [ &calls ]( const Event& ) { ++calls; } ), 0u );
    EXPECT_EQ( calls, 0u );

    Event ev {};
    EXPECT_FALSE( q.pop( ev ) );
}

TEST( SfxQueueTest, DrainDeliversInFifoOrderAndEmptiesTheQueue )
{
    Queue q {};
    EXPECT_TRUE( q.push( Kind::PaddlePing, 1.10f ) );
    EXPECT_TRUE( q.push( Kind::DestroyBrick, 1.25f ) );
    EXPECT_TRUE( q.push( Kind::WallPong, 0.95f ) );
    EXPECT_TRUE( q.push( Kind::ArmorHit, 1.25f ) );
    EXPECT_TRUE( q.push( Kind::MagRelease ) );
    EXPECT_EQ( q.size(), 5u );

    std::array<Event, 5> seen {};
    std::size_t n = 0u;
    EXPECT_EQ( q.drain( [ & ]( const Event& ev ) { seen[ n++ ] = ev; } ), 5u );
    ASSERT_EQ( n, 5u );
    EXPECT_EQ( seen[ 0 ].kind, Kind::PaddlePing );
    EXPECT_FLOAT_EQ( seen[ 0 ].pitch, 1.10f );
    EXPECT_EQ( seen[ 1 ].kind, Kind::DestroyBrick );
    EXPECT_FLOAT_EQ( seen[ 1 ].pitch, 1.25f );
    EXPECT_EQ( seen[ 2 ].kind, Kind::WallPong );
    EXPECT_FLOAT_EQ( seen[ 2 ].pitch, 0.95f );
    EXPECT_EQ( seen[ 3 ].kind, Kind::ArmorHit );
    EXPECT_EQ( seen[ 4 ].kind, Kind::MagRelease );
    EXPECT_FLOAT_EQ( seen[ 4 ].pitch, SfxQueue::kDefaultPitch );
    EXPECT_TRUE( q.empty() );
}

TEST( SfxQueueTest, FifoOrderSurvivesRingWrapAround )
{
    Queue q {};
    // Move the head close to the end of the storage, then push across the wrap point.
    for ( std::size_t i = 0; i < SfxQueue::kCapacity - 3u; ++i )
        ASSERT_TRUE( q.push( Kind::WallPong ) );
    q.drain( []( const Event& ) {} );
    for ( std::size_t i = 0; i < 10u; ++i )
        ASSERT_TRUE( q.push( kAllKinds[ i % kKindCount ], 0.5f + 0.1f * static_cast<float>( i ) ) );

    std::size_t i = 0u;
    q.drain( [ &i ]( const Event& ev ) {
        EXPECT_EQ( ev.kind, kAllKinds[ i % kKindCount ] );
        EXPECT_FLOAT_EQ( ev.pitch, 0.5f + 0.1f * static_cast<float>( i ) );
        ++i;
    } );
    EXPECT_EQ( i, 10u );
}

TEST( SfxQueueTest, OverflowDropsNewestAndCountsDrops )
{
    Queue q {};
    for ( std::size_t i = 0; i < SfxQueue::kCapacity; ++i )
        ASSERT_TRUE( q.push( Kind::DestroyBrick, 1.0f + 0.01f * static_cast<float>( i % 50u ) ) );
    EXPECT_TRUE( q.full() );
    EXPECT_FALSE( q.push( Kind::PaddlePing, 1.5f ) );
    EXPECT_FALSE( q.push( Kind::WallPong, 1.5f ) );
    EXPECT_EQ( q.size(), SfxQueue::kCapacity );
    EXPECT_EQ( q.droppedCount(), 2u );

    // The oldest triggers survive, in order; none of the rejected ones leaked in.
    std::size_t i = 0u;
    q.drain( [ &i ]( const Event& ev ) {
        EXPECT_EQ( ev.kind, Kind::DestroyBrick );
        EXPECT_FLOAT_EQ( ev.pitch, 1.0f + 0.01f * static_cast<float>( i % 50u ) );
        ++i;
    } );
    EXPECT_EQ( i, SfxQueue::kCapacity );
    EXPECT_TRUE( q.push( Kind::PaddlePing ) ); // space again after the drain
}

TEST( SfxQueueTest, InvalidKindIsRejected )
{
    Queue q {};
    EXPECT_FALSE( q.push( Kind::Count ) );
    EXPECT_FALSE( q.push( static_cast<Kind>( 200 ) ) );
    EXPECT_TRUE( q.empty() );
    EXPECT_EQ( q.droppedCount(), 2u );
}

TEST( SfxQueueTest, PitchIsSanitizedOnPush )
{
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FLOAT_EQ( SfxQueue::sanitizePitch( nan ), 1.0f );
    EXPECT_FLOAT_EQ( SfxQueue::sanitizePitch( inf ), 1.0f );
    EXPECT_FLOAT_EQ( SfxQueue::sanitizePitch( -inf ), 1.0f );
    EXPECT_FLOAT_EQ( SfxQueue::sanitizePitch( 0.0f ), 0.5f );
    EXPECT_FLOAT_EQ( SfxQueue::sanitizePitch( -3.0f ), 0.5f );
    EXPECT_FLOAT_EQ( SfxQueue::sanitizePitch( 9.0f ), 2.0f );
    EXPECT_FLOAT_EQ( SfxQueue::sanitizePitch( 1.18f ), 1.18f );

    Queue q {};
    q.push( Kind::DestroyBrick, nan );
    q.push( Kind::PaddlePing, inf );
    q.push( Kind::WallPong, -inf );
    q.push( Kind::ArmorHit, 0.1f );
    q.push( Kind::MagRelease, 7.5f );
    std::array<float, 5> expected { { 1.0f, 1.0f, 1.0f, 0.5f, 2.0f } };
    std::size_t i = 0u;
    q.drain( [ & ]( const Event& ev ) { EXPECT_FLOAT_EQ( ev.pitch, expected[ i++ ] ); } );
    EXPECT_EQ( i, 5u );
}

TEST( SfxQueueTest, ClearResetsContentAndDropCounter )
{
    Queue q {};
    for ( std::size_t i = 0; i < SfxQueue::kCapacity + 4u; ++i )
        q.push( Kind::WallPong );
    EXPECT_EQ( q.droppedCount(), 4u );
    q.clear();
    EXPECT_TRUE( q.empty() );
    EXPECT_EQ( q.droppedCount(), 0u );
    std::size_t calls = 0u;
    q.drain( [ &calls ]( const Event& ) { ++calls; } );
    EXPECT_EQ( calls, 0u );
}

TEST( SfxQueueTest, SinkMayPushDuringDrain )
{
    Queue q {};
    q.push( Kind::PaddlePing );
    q.push( Kind::WallPong );
    std::size_t calls = 0u;
    // Each delivered trigger was removed first: a re-push lands behind the remaining ones.
    const std::size_t delivered = q.drain( [ & ]( const Event& ev ) {
        ++calls;
        if ( ev.kind == Kind::PaddlePing )
            q.push( Kind::ArmorHit );
    } );
    EXPECT_EQ( delivered, 3u );
    EXPECT_EQ( calls, 3u );
    EXPECT_TRUE( q.empty() );
}

// 50,000 operations against a simple reference model: pushes (in single steps and in bursts that
// overrun the capacity), single pops, drains and clears. FIFO order, size, both drop counters and
// pitch bounds must match at every step; the run must saturate the queue and wrap the ring cursor.
TEST( SfxQueueTest, DeterministicFuzzAgainstReferenceModel )
{
    constexpr std::size_t kSteps = 50000u;
    constexpr std::size_t kCap = SfxQueue::kCapacity;

    SplitMix64 rng { 0x5EEDF0E7A11ull };
    Queue q {};

    // Reference ring: plain array + indices, written independently of the queue under test.
    std::array<Event, kCap> model {};
    std::size_t modelHead = 0u;
    std::size_t modelCount = 0u;
    std::size_t modelDropped = 0u;

    std::size_t fullDrops = 0u;    // rejected because the queue was full
    std::size_t invalidDrops = 0u; // rejected because of Kind::Count
    std::size_t saturations = 0u;  // steps that left the queue exactly full
    std::size_t headWraps = 0u;    // times the read cursor wrapped past the end of the storage
    std::size_t maxCount = 0u;
    std::size_t totalDelivered = 0u;

    const std::array<float, 8> specials { {
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        -1.0f, 0.0f, 0.49f, 2.01f, 1000.0f
    } };

    auto randomPush = [ & ]( std::size_t step ) {
        // Mostly valid kinds, about 1 in 20 the invalid sentinel.
        const Kind kind = ( rng.below( 20u ) == 0u )
            ? Kind::Count
            : kAllKinds[ rng.below( static_cast<std::uint32_t>( kKindCount ) ) ];
        float pitch = 0.25f + static_cast<float>( rng.below( 2000u ) ) * 0.001f; // [0.25, 2.25)
        if ( rng.below( 10u ) == 0u )
            pitch = specials[ rng.below( static_cast<std::uint32_t>( specials.size() ) ) ];

        const bool accepted = q.push( kind, pitch );
        const bool valid = SfxQueue::isValid( kind );
        const bool modelAccepts = valid && modelCount < kCap;
        EXPECT_EQ( accepted, modelAccepts ) << "step " << step;
        if ( modelAccepts )
        {
            model[ ( modelHead + modelCount ) % kCap ] = Event { kind, SfxQueue::sanitizePitch( pitch ) };
            ++modelCount;
            return;
        }
        ++modelDropped;
        if ( valid )
            ++fullDrops;
        else
            ++invalidDrops;
    };

    auto checkEvent = [ & ]( const Event& ev, std::size_t offset ) {
        const Event& want = model[ ( modelHead + offset ) % kCap ];
        return ev.kind == want.kind && ev.pitch == want.pitch && SfxQueue::isValid( ev.kind ) &&
               std::isfinite( ev.pitch ) && ev.pitch >= SfxQueue::kMinPitch && ev.pitch <= SfxQueue::kMaxPitch;
    };

    auto advanceHead = [ & ]( std::size_t n ) {
        if ( n > 0u && modelHead + n >= kCap )
            ++headWraps;
        modelHead = ( modelHead + n ) % kCap;
        modelCount -= n;
    };

    for ( std::size_t step = 0u; step < kSteps; ++step )
    {
        const std::uint32_t op = rng.below( 100u );
        if ( op < 55u )
        {
            randomPush( step );
        }
        else if ( op < 60u )
        {
            // Burst: a chain blast worth of triggers in one tick, often past the capacity.
            const std::uint32_t burst = 8u + rng.below( 96u );
            for ( std::uint32_t i = 0u; i < burst; ++i )
                randomPush( step );
        }
        else if ( op < 82u )
        {
            Event ev {};
            const bool got = q.pop( ev );
            ASSERT_EQ( got, modelCount > 0u ) << "step " << step;
            if ( got )
            {
                ASSERT_TRUE( checkEvent( ev, 0u ) ) << "step " << step;
                advanceHead( 1u );
                ++totalDelivered;
            }
        }
        else if ( op < 98u )
        {
            std::size_t delivered = 0u;
            bool ok = true;
            q.drain( [ & ]( const Event& ev ) {
                ok = ok && delivered < modelCount && checkEvent( ev, delivered );
                ++delivered;
            } );
            ASSERT_TRUE( ok ) << "step " << step;
            ASSERT_EQ( delivered, modelCount ) << "step " << step;
            totalDelivered += delivered;
            advanceHead( delivered );
        }
        else
        {
            q.clear();
            modelHead = 0u;
            modelCount = 0u;
            modelDropped = 0u;
        }

        ASSERT_FALSE( ::testing::Test::HasFailure() ) << "step " << step;
        ASSERT_EQ( q.size(), modelCount ) << "step " << step;
        ASSERT_EQ( q.full(), modelCount == kCap ) << "step " << step;
        ASSERT_EQ( q.droppedCount(), modelDropped ) << "step " << step;
        ASSERT_LE( q.size(), kCap );
        maxCount = ( std::max )( maxCount, modelCount );
        saturations += ( modelCount == kCap ) ? 1u : 0u;
    }

    // The run exercised real traffic: full-queue rejections (not only invalid kinds), repeated
    // saturation and many wraps of the ring cursor.
    EXPECT_EQ( maxCount, kCap );
    EXPECT_GT( fullDrops, 0u );
    EXPECT_GT( invalidDrops, 0u );
    EXPECT_GT( saturations, 100u );
    EXPECT_GT( headWraps, 100u );
    EXPECT_GT( totalDelivered, kSteps / 4u );
    std::printf( "[fuzz] maxCount=%zu fullDrops=%zu invalidDrops=%zu saturations=%zu headWraps=%zu delivered=%zu\n",
                 maxCount, fullDrops, invalidDrops, saturations, headWraps, totalDelivered );
}
