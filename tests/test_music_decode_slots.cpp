#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include <gtest/gtest.h>

#include "MusicDecodeSlots.hpp"

using MusicDecode::Acquire;
using MusicDecode::DecodedPcm;
using MusicDecode::SlotState;

namespace
{
    constexpr std::size_t kSlots = 7u;
    using Table = MusicDecode::SlotTable<kSlots>;

    DecodedPcm makePcm( std::size_t frames, std::int16_t marker )
    {
        DecodedPcm pcm;
        pcm.samples.assign( frames * 2u, marker );
        pcm.sampleRate = 44100;
        pcm.channels = 2;
        pcm.durationSec = static_cast<double>( frames ) / 44100.0;
        return pcm;
    }

    // Test-side gate: lets the fake worker hold a decode open until the test releases it.
    struct Latch
    {
        std::mutex mtx;
        std::condition_variable cv;
        bool open { false };

        void release()
        {
            {
                std::lock_guard<std::mutex> lock( mtx );
                open = true;
            }
            cv.notify_all();
        }

        void wait()
        {
            std::unique_lock<std::mutex> lock( mtx );
            cv.wait( lock, [ this ]() { return open; } );
        }
    };
} // namespace

TEST( MusicDecodeSlotsTest, WorkerClaimsInPriorityOrderAndPublishes )
{
    Table t {};
    for ( std::size_t i = 0; i < kSlots; ++i )
        EXPECT_EQ( t.state( i ), SlotState::Pending );

    std::size_t idx = 99u;
    ASSERT_TRUE( t.claimNext( idx ) );
    EXPECT_EQ( idx, 0u );
    EXPECT_EQ( t.state( 0 ), SlotState::Decoding );
    t.publish( 0, true, makePcm( 100, 7 ) );
    EXPECT_EQ( t.state( 0 ), SlotState::Ready );
    EXPECT_EQ( t.heldPcmBytes( 0 ), 100u * 2u * sizeof( std::int16_t ) );

    ASSERT_TRUE( t.claimNext( idx ) );
    EXPECT_EQ( idx, 1u );
    t.publish( 1, false, DecodedPcm {} );
    EXPECT_EQ( t.state( 1 ), SlotState::Failed );
    EXPECT_EQ( t.heldPcmBytes( 1 ), 0u );

    // An "ok" result without samples is a failure, not an empty Ready track.
    ASSERT_TRUE( t.claimNext( idx ) );
    EXPECT_EQ( idx, 2u );
    t.publish( 2, true, DecodedPcm {} );
    EXPECT_EQ( t.state( 2 ), SlotState::Failed );
}

TEST( MusicDecodeSlotsTest, AcquireReadyHandsOverPcmAndReleasesTableRam )
{
    Table t {};
    std::size_t idx = 0u;
    ASSERT_TRUE( t.claimNext( idx ) );
    t.publish( idx, true, makePcm( 4410, 3 ) );

    DecodedPcm pcm;
    EXPECT_EQ( t.acquire( 0, pcm ), Acquire::Ready );
    EXPECT_EQ( pcm.samples.size(), 4410u * 2u );
    EXPECT_EQ( pcm.samples.front(), 3 );
    EXPECT_EQ( pcm.sampleRate, 44100 );
    EXPECT_EQ( pcm.channels, 2 );
    EXPECT_EQ( t.heldPcmBytes( 0 ), 0u ); // the table keeps no copy
    EXPECT_EQ( t.state( 0 ), SlotState::Uploaded );

    // The caller uploads, then frees its PCM (capacity included).
    pcm.release();
    EXPECT_TRUE( pcm.samples.empty() );
    EXPECT_EQ( pcm.samples.capacity(), 0u );
    t.finishUpload( 0, true );
    EXPECT_EQ( t.state( 0 ), SlotState::Uploaded );

    DecodedPcm again;
    EXPECT_EQ( t.acquire( 0, again ), Acquire::Uploaded );
    EXPECT_TRUE( again.samples.empty() );
}

TEST( MusicDecodeSlotsTest, MainThreadClaimsPendingAndWorkerSkipsIt )
{
    Table t {};
    DecodedPcm pcm;
    // Victory requested before the worker reached it: the main thread decodes it itself.
    EXPECT_EQ( t.acquire( 6, pcm ), Acquire::Claimed );
    EXPECT_EQ( t.state( 6 ), SlotState::Decoding );

    std::size_t idx = 0u;
    std::vector<std::size_t> workerClaims;
    while ( t.claimNext( idx ) )
        workerClaims.push_back( idx );
    EXPECT_EQ( workerClaims, ( std::vector<std::size_t> { 0u, 1u, 2u, 3u, 4u, 5u } ) );
    EXPECT_EQ( t.decodeClaims( 6 ), 1u );

    t.finishUpload( 6, true );
    EXPECT_EQ( t.state( 6 ), SlotState::Uploaded );
    EXPECT_EQ( t.acquire( 6, pcm ), Acquire::Uploaded );
}

TEST( MusicDecodeSlotsTest, FailedIsFinalAndNeverRetried )
{
    Table t {};
    DecodedPcm pcm;
    EXPECT_EQ( t.acquire( 3, pcm ), Acquire::Claimed );
    t.finishUpload( 3, false ); // decode or upload failed on the main thread
    EXPECT_EQ( t.state( 3 ), SlotState::Failed );
    EXPECT_EQ( t.acquire( 3, pcm ), Acquire::Failed );
    EXPECT_EQ( t.decodeClaims( 3 ), 1u );

    std::size_t idx = 0u;
    while ( t.claimNext( idx ) )
        EXPECT_NE( idx, 3u );

    // Out-of-range slots are rejected without touching anything.
    EXPECT_EQ( t.acquire( kSlots, pcm ), Acquire::Failed );
    t.publish( kSlots, true, makePcm( 1, 1 ) );
    t.finishUpload( kSlots, true );
    t.abandon( kSlots );
}

TEST( MusicDecodeSlotsTest, TakeAnyReadyRespectsTheIdleUploadBudget )
{
    Table t {};
    std::size_t idx = 0u;
    ASSERT_TRUE( t.claimNext( idx ) ); // slot 0: large
    t.publish( idx, true, makePcm( 100000, 1 ) );
    ASSERT_TRUE( t.claimNext( idx ) ); // slot 1: small
    t.publish( idx, true, makePcm( 1000, 2 ) );

    DecodedPcm pcm;
    std::size_t taken = 99u;
    const std::size_t budget = 1000u * 2u * sizeof( std::int16_t );
    ASSERT_TRUE( t.takeAnyReady( taken, pcm, budget ) );
    EXPECT_EQ( taken, 1u );
    EXPECT_EQ( pcm.samples.front(), 2 );
    t.finishUpload( taken, true );
    EXPECT_FALSE( t.takeAnyReady( taken, pcm, budget ) ); // slot 0 waits for an on-demand upload
    EXPECT_EQ( t.state( 0 ), SlotState::Ready );

    EXPECT_EQ( t.acquire( 0, pcm ), Acquire::Ready );
    EXPECT_EQ( pcm.samples.size(), 200000u );
}

TEST( MusicDecodeSlotsTest, StopEndsTheWorkerLoopAndAbandonRevertsToPending )
{
    Table t {};
    std::size_t idx = 0u;
    ASSERT_TRUE( t.claimNext( idx ) );
    EXPECT_FALSE( t.stopRequested() );
    t.requestStop();
    EXPECT_TRUE( t.stopRequested() );
    EXPECT_TRUE( t.stopFlag().load() );
    EXPECT_FALSE( t.claimNext( idx ) );

    t.abandon( 0 );
    EXPECT_EQ( t.state( 0 ), SlotState::Pending );
    EXPECT_EQ( t.heldPcmBytes( 0 ), 0u );
}

// The main thread asks for the very track the worker is decoding: it waits for that single track
// (released as soon as it is published) and never decodes it a second time.
TEST( MusicDecodeSlotsTest, AcquireWaitsForTheWorkerInsteadOfDoubleDecoding )
{
    Table t {};
    Latch decodeGate;
    std::atomic<bool> workerClaimedFirst { false };

    std::thread worker( [ & ]() {
        std::size_t idx = 0u;
        while ( t.claimNext( idx ) )
        {
            if ( idx == 0u )
            {
                workerClaimedFirst.store( true );
                decodeGate.wait(); // still "decoding" track 0
            }
            t.publish( idx, true, makePcm( 64, static_cast<std::int16_t>( idx + 1u ) ) );
        }
    } );

    while ( !workerClaimedFirst.load() )
        std::this_thread::yield();

    Acquire result = Acquire::Stopped;
    DecodedPcm pcm;
    std::thread mainThread( [ & ]() { result = t.acquire( 0, pcm ); } );
    std::this_thread::sleep_for( std::chrono::milliseconds( 20 ) );
    EXPECT_EQ( t.state( 0 ), SlotState::Decoding ); // the waiter did not steal or restart it
    decodeGate.release();

    mainThread.join();
    worker.join();

    EXPECT_EQ( result, Acquire::Ready );
    ASSERT_FALSE( pcm.samples.empty() );
    EXPECT_EQ( pcm.samples.front(), 1 );
    for ( std::size_t i = 0; i < kSlots; ++i )
        EXPECT_EQ( t.decodeClaims( i ), 1u ) << "slot " << i;
}

TEST( MusicDecodeSlotsTest, StopWakesAWaitingAcquireWithoutDeadlock )
{
    Table t {};
    Latch decodeGate;
    std::atomic<bool> claimed { false };

    std::thread worker( [ & ]() {
        std::size_t idx = 0u;
        if ( !t.claimNext( idx ) )
            return;
        claimed.store( true );
        decodeGate.wait();
        // The decoder notices the stop flag between packets and gives the slot back.
        if ( t.stopRequested() )
            t.abandon( idx );
        else
            t.publish( idx, true, makePcm( 8, 1 ) );
    } );
    while ( !claimed.load() )
        std::this_thread::yield();

    Acquire result = Acquire::Ready;
    std::thread waiter( [ & ]() {
        DecodedPcm pcm;
        result = t.acquire( 0, pcm );
    } );
    std::this_thread::sleep_for( std::chrono::milliseconds( 20 ) );
    t.requestStop(); // ~SoundManager(): wakes the waiter even though slot 0 is still Decoding
    waiter.join();
    EXPECT_EQ( result, Acquire::Stopped );

    decodeGate.release();
    worker.join();
    EXPECT_EQ( t.state( 0 ), SlotState::Pending );
}

// requestStop() racing with the worker's abandon() (Decoding -> Pending): in either order, acquire()
// reports Stopped and never claims the abandoned slot for a second decode.
TEST( MusicDecodeSlotsTest, StopThenAbandonNeverReclaimsTheSlot )
{
    // Stop first, then the worker gives the slot back.
    {
        Table t {};
        std::size_t idx = 0u;
        ASSERT_TRUE( t.claimNext( idx ) );
        t.requestStop();
        t.abandon( idx );
        ASSERT_EQ( t.state( idx ), SlotState::Pending );

        DecodedPcm pcm;
        EXPECT_EQ( t.acquire( idx, pcm ), Acquire::Stopped );
        EXPECT_EQ( t.decodeClaims( idx ), 1u );
        EXPECT_EQ( t.state( idx ), SlotState::Pending );
        EXPECT_TRUE( pcm.samples.empty() );
        // Untouched Pending slots are not claimed after a stop either.
        EXPECT_EQ( t.acquire( 5, pcm ), Acquire::Stopped );
        EXPECT_EQ( t.decodeClaims( 5 ), 0u );
    }

    // A waiter blocked on the decoding slot: stop and abandon land while it waits.
    for ( int round = 0; round < 100; ++round )
    {
        Table t {};
        std::size_t idx = 0u;
        ASSERT_TRUE( t.claimNext( idx ) );

        std::atomic<bool> waiting { false };
        Acquire result = Acquire::Ready;
        std::thread waiter( [ & ]() {
            DecodedPcm pcm;
            waiting.store( true );
            result = t.acquire( 0, pcm );
        } );
        while ( !waiting.load() )
            std::this_thread::yield();
        if ( round % 2 == 0 )
            std::this_thread::yield();

        // The decoder sees the stop flag between packets and hands the slot back.
        t.requestStop();
        t.abandon( 0 );
        waiter.join();

        EXPECT_EQ( result, Acquire::Stopped ) << "round " << round;
        EXPECT_EQ( t.decodeClaims( 0 ), 1u ) << "round " << round;
        EXPECT_EQ( t.state( 0 ), SlotState::Pending ) << "round " << round;
    }
}

// Producer / consumer stress: a worker decodes every slot while the main thread requests tracks in
// a deterministic scrambled order, some of them before the worker gets there. Every track ends up
// Uploaded exactly once, nothing is decoded twice, no PCM is left in the table.
TEST( MusicDecodeSlotsTest, ConcurrentProducerConsumerNeverDoubleDecodes )
{
    constexpr int kRounds = 200;
    const std::array<std::size_t, kSlots> order { { 6u, 0u, 5u, 1u, 4u, 2u, 3u } };

    for ( int round = 0; round < kRounds; ++round )
    {
        Table t {};
        std::atomic<unsigned int> workerDecodes { 0u };

        std::thread worker( [ & ]() {
            std::size_t idx = 0u;
            while ( t.claimNext( idx ) )
            {
                workerDecodes.fetch_add( 1u );
                if ( ( static_cast<std::size_t>( round ) + idx ) % 3u == 0u )
                    std::this_thread::yield();
                const bool ok = ( idx != 4u ) || ( round % 5 != 0 ); // occasional decode failure
                t.publish( idx, ok, ok ? makePcm( 32 + idx, static_cast<std::int16_t>( idx ) ) : DecodedPcm {} );
            }
        } );

        unsigned int mainDecodes = 0u;
        for ( std::size_t k = 0; k < kSlots; ++k )
        {
            const std::size_t slot = order[ ( k + static_cast<std::size_t>( round ) ) % kSlots ];
            DecodedPcm pcm;
            switch ( t.acquire( slot, pcm ) )
            {
                case Acquire::Claimed:
                    ++mainDecodes;
                    t.finishUpload( slot, true );
                break;
                case Acquire::Ready:
                    // EXPECT (not ASSERT) while the worker thread is still running.
                    EXPECT_EQ( pcm.samples.size(), ( 32u + slot ) * 2u );
                    EXPECT_TRUE( !pcm.samples.empty() && pcm.samples.front() == static_cast<std::int16_t>( slot ) );
                    pcm.release();
                    t.finishUpload( slot, true );
                break;
                case Acquire::Failed:
                    EXPECT_EQ( slot, 4u );
                break;
                case Acquire::Uploaded:
                case Acquire::Stopped:
                    ADD_FAILURE() << "unexpected result for slot " << slot;
                break;
            }
        }
        worker.join();

        EXPECT_EQ( workerDecodes.load() + mainDecodes, kSlots ) << "round " << round;
        for ( std::size_t i = 0; i < kSlots; ++i )
        {
            EXPECT_EQ( t.decodeClaims( i ), 1u ) << "round " << round << " slot " << i;
            EXPECT_EQ( t.heldPcmBytes( i ), 0u ) << "round " << round << " slot " << i;
            const SlotState s = t.state( i );
            EXPECT_TRUE( s == SlotState::Uploaded || ( i == 4u && s == SlotState::Failed ) )
                << "round " << round << " slot " << i;
        }
    }
}
