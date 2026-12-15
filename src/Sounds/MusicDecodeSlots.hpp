#pragma once

// MusicDecodeSlots: hand-off table between SoundManager's background music pre-decoder and the
// main (OpenAL) thread.
//
// Pure C++17 (no OpenAL / FFmpeg / wx), so the state machine is unit-testable headless. One slot per
// music track:
//
//   Pending  --claimNext() (worker) / acquire() (main)-->  Decoding
//   Decoding --publish( ok )-->                            Ready | Failed
//   Decoding --abandon() (decode cut short by stop)-->     Pending
//   Ready    --acquire() / takeAnyReady() (main)-->        Uploaded (PCM handed to the uploader)
//   Decoding (claimed by main) / Uploaded --finishUpload( ok )--> Uploaded | Failed
//
// Only the worker runs claimNext(); only the main thread runs acquire(), takeAnyReady() and
// finishUpload(), so a track is decoded exactly once: whoever claims a Pending slot decodes it, and
// a main thread that asks for a track the worker is decoding waits on the condition variable for
// that single track. requestStop() wakes every waiter, so shutdown never deadlocks.
//
// Uploaded means the main thread owns the track: its PCM has left the table (RAM is released as
// soon as the caller uploads and frees it) and only the main thread touches the OpenAL buffer.

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

namespace MusicDecode
{
    enum class SlotState : std::uint8_t
    {
        Pending = 0,
        Decoding,
        Ready,
        Uploaded,
        Failed,
    };

    // Interleaved signed 16-bit PCM, ready for alBufferData().
    struct DecodedPcm
    {
        std::vector<std::int16_t> samples;
        int sampleRate { 0 };
        int channels { 0 };
        double durationSec { 0.0 };

        std::size_t byteSize() const noexcept { return samples.size() * sizeof( std::int16_t ); }

        // Frees the sample storage (capacity included), not just the size.
        void release() noexcept
        {
            std::vector<std::int16_t>().swap( samples );
            sampleRate = 0;
            channels = 0;
            durationSec = 0.0;
        }
    };

    enum class DecodeResult : std::uint8_t
    {
        Ok = 0,
        Failed,
        Aborted, // stop requested mid-decode: the slot goes back to Pending
    };

    // What the main thread must do with a track it wants to play.
    enum class Acquire : std::uint8_t
    {
        Uploaded = 0, // already on the main thread: use the existing buffer
        Ready,        // PCM handed over (outPcm): upload it, then finishUpload()
        Claimed,      // nobody decoded it yet: decode it now on the calling thread, then finishUpload()
        Failed,       // decode or upload failed earlier: no music for this track
        Stopped,      // shutdown requested while the track was still being decoded elsewhere
    };

    template <std::size_t N>
    class SlotTable
    {
        public:
            static constexpr std::size_t kSlotCount = N;

            // Worker: claims the first Pending slot in table (priority) order. False once every
            // slot is claimed or a stop was requested.
            bool claimNext( std::size_t& outIdx )
            {
                std::lock_guard<std::mutex> lock( m_mtx );
                if ( m_stop.load( std::memory_order_relaxed ) )
                    return false;
                for ( std::size_t i = 0; i < N; ++i )
                {
                    if ( m_slots[ i ].state == SlotState::Pending )
                    {
                        m_slots[ i ].state = SlotState::Decoding;
                        ++m_slots[ i ].decodeClaims;
                        outIdx = i;
                        return true;
                    }
                }
                return false;
            }

            // Worker: stores the decode result (Decoding -> Ready / Failed) and wakes waiters.
            void publish( std::size_t idx, bool ok, DecodedPcm&& pcm )
            {
                if ( idx >= N )
                    return;
                {
                    std::lock_guard<std::mutex> lock( m_mtx );
                    Slot& slot = m_slots[ idx ];
                    if ( slot.state != SlotState::Decoding )
                        return;
                    if ( ok && !pcm.samples.empty() )
                    {
                        slot.pcm = std::move( pcm );
                        slot.state = SlotState::Ready;
                    }
                    else
                    {
                        slot.pcm.release();
                        slot.state = SlotState::Failed;
                    }
                }
                m_cv.notify_all();
            }

            // Worker: the decode was cut short by a stop request (Decoding -> Pending).
            void abandon( std::size_t idx )
            {
                if ( idx >= N )
                    return;
                {
                    std::lock_guard<std::mutex> lock( m_mtx );
                    Slot& slot = m_slots[ idx ];
                    if ( slot.state != SlotState::Decoding )
                        return;
                    slot.pcm.release();
                    slot.state = SlotState::Pending;
                }
                m_cv.notify_all();
            }

            // Main thread: resolves a track for playback. Blocks only while another thread is
            // decoding this very track (never double-decodes it); once a stop is requested it
            // returns Stopped (waking any wait) and claims nothing.
            Acquire acquire( std::size_t idx, DecodedPcm& outPcm )
            {
                if ( idx >= N )
                    return Acquire::Failed;
                std::unique_lock<std::mutex> lock( m_mtx );
                Slot& slot = m_slots[ idx ];
                m_cv.wait( lock, [ this, &slot ]() {
                    return slot.state != SlotState::Decoding || m_stop.load( std::memory_order_relaxed );
                } );
                // Shutting down: never claim a slot a stopped worker has just abandoned (Decoding ->
                // Pending), whatever order requestStop() and abandon() ran in.
                if ( m_stop.load( std::memory_order_relaxed ) )
                    return Acquire::Stopped;
                switch ( slot.state )
                {
                    case SlotState::Pending:
                        slot.state = SlotState::Decoding;
                        ++slot.decodeClaims;
                        return Acquire::Claimed;
                    case SlotState::Ready:
                        handOver( slot, outPcm );
                        return Acquire::Ready;
                    case SlotState::Uploaded:
                        return Acquire::Uploaded;
                    case SlotState::Failed:
                        return Acquire::Failed;
                    case SlotState::Decoding:
                        break;
                }
                return Acquire::Stopped;
            }

            // Main thread: takes the first Ready track whose PCM is at most maxBytes (an idle-time
            // upload must stay cheap). False when there is none.
            bool takeAnyReady( std::size_t& outIdx, DecodedPcm& outPcm, std::size_t maxBytes )
            {
                std::lock_guard<std::mutex> lock( m_mtx );
                for ( std::size_t i = 0; i < N; ++i )
                {
                    Slot& slot = m_slots[ i ];
                    if ( slot.state == SlotState::Ready && slot.pcm.byteSize() <= maxBytes )
                    {
                        handOver( slot, outPcm );
                        outIdx = i;
                        return true;
                    }
                }
                return false;
            }

            // Main thread: result of its own decode (Acquire::Claimed) or of the upload of handed-over
            // PCM. A failure is final: the track is not decoded again.
            void finishUpload( std::size_t idx, bool ok )
            {
                if ( idx >= N )
                    return;
                {
                    std::lock_guard<std::mutex> lock( m_mtx );
                    Slot& slot = m_slots[ idx ];
                    if ( slot.state != SlotState::Decoding && slot.state != SlotState::Uploaded )
                        return;
                    slot.pcm.release();
                    slot.state = ok ? SlotState::Uploaded : SlotState::Failed;
                }
                m_cv.notify_all();
            }

            // Ends the worker loop at its next check and wakes every acquire() waiter.
            void requestStop()
            {
                {
                    std::lock_guard<std::mutex> lock( m_mtx );
                    m_stop.store( true, std::memory_order_relaxed );
                }
                m_cv.notify_all();
            }

            // Lock-free: polled by the decoder between packets.
            const std::atomic<bool>& stopFlag() const noexcept { return m_stop; }
            bool stopRequested() const noexcept { return m_stop.load( std::memory_order_relaxed ); }

            SlotState state( std::size_t idx ) const
            {
                std::lock_guard<std::mutex> lock( m_mtx );
                return idx < N ? m_slots[ idx ].state : SlotState::Failed;
            }

            // How many times the slot was claimed for decoding (1 at most unless a stop abandoned it).
            unsigned int decodeClaims( std::size_t idx ) const
            {
                std::lock_guard<std::mutex> lock( m_mtx );
                return idx < N ? m_slots[ idx ].decodeClaims : 0u;
            }

            // PCM bytes still held by the table for this slot (0 once handed over).
            std::size_t heldPcmBytes( std::size_t idx ) const
            {
                std::lock_guard<std::mutex> lock( m_mtx );
                return idx < N ? m_slots[ idx ].pcm.byteSize() : 0u;
            }

        private:
            struct Slot
            {
                SlotState state { SlotState::Pending };
                DecodedPcm pcm {};
                unsigned int decodeClaims { 0u };
            };

            static void handOver( Slot& slot, DecodedPcm& outPcm )
            {
                outPcm = std::move( slot.pcm );
                slot.pcm = DecodedPcm {}; // re-initialized: the table keeps no copy of the samples
                slot.state = SlotState::Uploaded;
            }

            mutable std::mutex m_mtx;
            std::condition_variable m_cv;
            std::array<Slot, N> m_slots {};
            std::atomic<bool> m_stop { false };
    };
} // namespace MusicDecode
