#pragma once

// SfxQueue: fixed-capacity FIFO of gameplay SFX triggers (brick destroyed, paddle / wall contact,
// armor hit, Mag-Lock release) raised inside the 120 Hz fixed step.
//
// ShapesManager::update() pushes here instead of posting wx events: a queued wx event is only
// dispatched on the next frame, after render() has already blocked in DwmFlush(), which delayed
// every hit sound by one full frame. RenderWindow::onIdle() drains the queue into SoundManager
// right after the fixed steps and before the frame is presented.
//
// Pure C++17 (no OpenAL / wx / GL), allocation-free (std::array storage), so it is unit-testable
// headless and safe in the step loop. Overflow policy: drop-newest (the oldest, already late
// triggers are kept in order); every drop is counted. Pitch is sanitized on push: non-finite
// values become 1, finite values are clamped to [0.5, 2].

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace SfxQueue
{
    // No enumerator may be called None: X11 headers (pulled in by GLEW on Linux) define it as a macro.
    enum class Kind : std::uint8_t
    {
        DestroyBrick = 0,
        PaddlePing,
        WallPong,
        ArmorHit,
        MagRelease,
        Count
    };

    inline constexpr float kMinPitch = 0.5f;
    inline constexpr float kMaxPitch = 2.0f;
    inline constexpr float kDefaultPitch = 1.0f;

    // Matches SoundManager's stereo source pool (64): a single frame can never usefully start more.
    inline constexpr std::size_t kCapacity = 64u;

    constexpr bool isValid( Kind kind ) noexcept
    {
        return static_cast<std::size_t>( kind ) < static_cast<std::size_t>( Kind::Count );
    }

    inline float sanitizePitch( float pitch ) noexcept
    {
        return std::isfinite( pitch ) ? std::clamp( pitch, kMinPitch, kMaxPitch ) : kDefaultPitch;
    }

    struct Event
    {
        Kind kind { Kind::DestroyBrick };
        float pitch { kDefaultPitch };
    };

    class Queue
    {
        public:
            static constexpr std::size_t capacity() noexcept { return kCapacity; }

            std::size_t size() const noexcept { return m_count; }
            bool empty() const noexcept { return m_count == 0u; }
            bool full() const noexcept { return m_count == kCapacity; }
            // Triggers rejected since construction / the last clear() (queue full or invalid kind).
            std::size_t droppedCount() const noexcept { return m_dropped; }

            // Returns false (and counts a drop) when the queue is full or the kind is invalid.
            bool push( Kind kind, float pitch = kDefaultPitch ) noexcept
            {
                if ( !isValid( kind ) || full() )
                {
                    ++m_dropped;
                    return false;
                }
                m_slots[ ( m_head + m_count ) % kCapacity ] = Event { kind, sanitizePitch( pitch ) };
                ++m_count;
                return true;
            }

            // Removes the oldest trigger; false when empty.
            bool pop( Event& out ) noexcept
            {
                if ( m_count == 0u )
                    return false;
                out = m_slots[ m_head ];
                m_head = ( m_head + 1u ) % kCapacity;
                --m_count;
                return true;
            }

            // Hands every queued trigger to sink( const Event& ) in FIFO order and leaves the queue
            // empty. Each trigger is removed before sink runs, so a sink that pushes again is safe.
            template <class Sink>
            std::size_t drain( Sink&& sink )
            {
                std::size_t delivered = 0u;
                Event ev {};
                while ( pop( ev ) )
                {
                    sink( static_cast<const Event&>( ev ) );
                    ++delivered;
                }
                return delivered;
            }

            void clear() noexcept
            {
                m_head = 0u;
                m_count = 0u;
                m_dropped = 0u;
            }

        private:
            std::array<Event, kCapacity> m_slots {};
            std::size_t m_head { 0u };
            std::size_t m_count { 0u };
            std::size_t m_dropped { 0u };
    };
} // namespace SfxQueue
