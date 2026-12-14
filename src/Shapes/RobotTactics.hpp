#pragma once

// RobotTactics: executive tactical planner for the autonomous manipulator (--robot / A key).
//
// Header-only C++17 with zero wx / GL / BioCore engine dependencies (BioCuratorBridge.hpp is the
// pure advice header). Every call works on fixed-size stack tables: zero heap allocations and
// zero PRNG calls per tick, so the robot is fully deterministic for a given game state.
//
//   * 21-angle ray-vs-expanded-AABB shot scoring (up to 2 side-wall bounces + roof reflection)
//     with real line-of-sight occlusion, exact RED blast-chain evaluation (BrickMechanics parity),
//     roof-breach / column-opening shots, BLUE armor finishers and YELLOW containers.
//   * Safe capsule interception (Split / MagLock) and Bio-AI driven chase-or-dodge of risky
//     capsules (OverheatPierce / LimiterOff); the ball always wins over any capsule.
//   * Mag-Lock translation aiming: slides the paddle during the hold to line up the fixed
//     launch vector with the best target before release.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

#include <glm/trigonometric.hpp>
#include <glm/common.hpp>

#include "AiProtocols.hpp"
#include "BallPhysics.hpp"
#include "BioCuratorBridge.hpp"
#include "BrickMechanics.hpp"

namespace RobotTactics
{
    inline constexpr std::size_t kMaxBricks          = 256u;
    inline constexpr std::size_t kMaxCapsules        = AiProtocols::kMaxActiveCapsules; // 3u
    inline constexpr std::size_t kCandidateAngles    = 21u;  // u in [-0.80, +0.80], step 0.08
    inline constexpr std::size_t kMagSweepSamples    = 15u;
    inline constexpr float       kMaxSafeU           = 0.80f;
    inline constexpr int         kMaxRayWallBounces  = 2;
    inline constexpr float       kOverheatMarginSec  = 0.22f;
    inline constexpr float       kUpwardMarginSec    = 0.25f;
    inline constexpr float       kMultiballMarginAdd = 0.06f;
    inline constexpr float       kCapsuleCatchInset  = 4.0f;
    inline constexpr float       kCapsuleDodgeMargin = 6.0f;
    inline constexpr float       kScoreImproveEps    = 1e-4f;
    inline constexpr float       kRayEps             = 1e-4f;

    struct TacticalWeights
    {
        float chainBlastWeight     { 1.35f }; // [0.60, 2.40]
        float tunnelWeight         { 1.15f }; // [0.50, 1.80]
        float armorFinishWeight    { 1.10f }; // [0.50, 1.70]
        float skillShotWeight      { 0.35f }; // [0.00, 0.90]
        float capsuleChaseWeight   { 1.00f }; // [0.25, 1.60]
        float riskyCapsuleAppetite { 0.15f }; // [-1.00, +1.00] (<0 avoid, >0 chase if safe)
        float safetyMarginSec      { 0.14f }; // [0.09, 0.30]
    };

    struct Profile
    {
        TacticalWeights weights {};
        bool bioModulated { false };
    };

    struct CapsuleView
    {
        float x { 0.0f };  // center X (box.center().x)
        float y { 0.0f };  // bottom Y (box.bottom())
        float w { AiProtocols::kCapsuleWidth };
        float h { AiProtocols::kCapsuleHeight };
        float vy { AiProtocols::kCapsuleFallSpeed }; // positive downward px/s
        AiProtocols::ProtocolKind kind { AiProtocols::ProtocolKind::None };
    };

    struct RuntimeContext
    {
        unsigned int dryBounces { 0u };
        bool         allowEmergencyCatch { true }; // false during Overheat
        bool         pierceActive { false };       // OverheatPierce active
        std::size_t  activeBallCount { 1u };
        Profile      profile {};
    };

    struct ShotCandidate
    {
        float u { 0.0f };
        float score { -1e30f };
        int   firstBrickIdx { -1 };
        int   wallBounces { 0 };
        bool  reachesRoof { false };
        bool  opensRoofColumn { false };
        int   blastKills { 0 };
        bool  secondaryChain { false };
    };

    enum class DecisionMode : std::uint8_t
    {
        TrackBallAim = 0,
        InterceptCapsule,
        DodgeRiskyCapsule,
        AimMagLocked,
        PrePositionUpward,
    };

    struct TacticalDecision
    {
        float         targetCenterX { 0.0f };
        float         chosenU { 0.0f };
        DecisionMode  mode { DecisionMode::TrackBallAim };
        bool          magAligned { false }; // informational: |bestPaddleLeft - curPaddleLeft| <= 2.0f
        ShotCandidate bestShot {};
    };

    static_assert( std::is_trivially_copyable_v<TacticalWeights>, "TacticalWeights must be POD" );
    static_assert( std::is_trivially_copyable_v<Profile>, "Profile must be POD" );
    static_assert( std::is_trivially_copyable_v<CapsuleView>, "CapsuleView must be POD" );

    namespace detail
    {
        using Shapes::Physics::Vec2;

        inline constexpr float kInf = std::numeric_limits<float>::infinity();

        inline float finiteOr( float v, float fallback ) noexcept
        {
            return std::isfinite( v ) ? v : fallback;
        }

        // std::clamp without its lo > hi UB: a non-finite or inverted range collapses to lo and a
        // non-finite value maps to lo.
        inline float clampSafe( float v, float lo, float hi ) noexcept
        {
            const float l = std::isfinite( lo ) ? lo : 0.0f;
            const float h = ( std::isfinite( hi ) && hi >= l ) ? hi : l;
            if ( !std::isfinite( v ) )
                return l;
            return std::clamp( v, l, h );
        }

        inline TacticalWeights sanitizeWeights( const TacticalWeights& in ) noexcept
        {
            const TacticalWeights def {};
            TacticalWeights w {};
            w.chainBlastWeight = clampSafe( finiteOr( in.chainBlastWeight, def.chainBlastWeight ), 0.60f, 2.40f );
            w.tunnelWeight = clampSafe( finiteOr( in.tunnelWeight, def.tunnelWeight ), 0.50f, 1.80f );
            w.armorFinishWeight = clampSafe( finiteOr( in.armorFinishWeight, def.armorFinishWeight ), 0.50f, 1.70f );
            w.skillShotWeight = clampSafe( finiteOr( in.skillShotWeight, def.skillShotWeight ), 0.00f, 0.90f );
            w.capsuleChaseWeight = clampSafe( finiteOr( in.capsuleChaseWeight, def.capsuleChaseWeight ), 0.25f, 1.60f );
            w.riskyCapsuleAppetite = clampSafe( finiteOr( in.riskyCapsuleAppetite, def.riskyCapsuleAppetite ), -1.00f, 1.00f );
            w.safetyMarginSec = clampSafe( finiteOr( in.safetyMarginSec, def.safetyMarginSec ), 0.09f, 0.30f );
            return w;
        }

        // Alive brick with its Minkowski-expanded box (by the ball radius) and original geometry.
        struct CompactBrick
        {
            float minX { 0.0f };
            float maxX { 0.0f };
            float minY { 0.0f };
            float maxY { 0.0f };
            float cx { 0.0f };
            float cy { 0.0f };
            float w { 0.0f };
            float h { 0.0f };
            int origIdx { -1 };
            unsigned char hp { 1 };
            unsigned char typeVal { 0 };
        };

        struct BrickTable
        {
            std::array<CompactBrick, kMaxBricks> items {};
            std::size_t count { 0u };
            float meanX { 0.0f };
            float lowestY { 0.0f };
            float topY { 0.0f };
            int armoredCount { 0 };
        };

        struct BlastEval
        {
            float score { -1.0f };
            int kills { 0 };
            bool secondary { false };
        };

        using BlastCache = std::array<BlastEval, kMaxBricks>;

        inline void buildBrickTable(
            const Shapes::Physics::BrickItem* bricks,
            std::size_t brickCount,
            float r,
            const Shapes::Physics::ArenaConfig& cfg,
            BrickTable& t ) noexcept
        {
            t.count = 0u;
            t.armoredCount = 0;
            float sumX = 0.0f;
            float lowest = kInf;
            float top = -kInf;
            if ( bricks != nullptr )
            {
                for ( std::size_t i = 0u; i < brickCount && t.count < kMaxBricks; ++i )
                {
                    const Shapes::Physics::BrickItem& b = bricks[ i ];
                    if ( !b.alive )
                        continue;
                    const Shapes::Physics::Aabb& box = b.box;
                    if ( !std::isfinite( box.x ) || !std::isfinite( box.y ) ||
                         !std::isfinite( box.w ) || !std::isfinite( box.h ) || box.w < 0.0f || box.h < 0.0f )
                        continue;
                    CompactBrick& c = t.items[ t.count ];
                    c.minX = box.left() - r;
                    c.maxX = box.right() + r;
                    c.minY = box.bottom() - r;
                    c.maxY = box.top() + r;
                    c.cx = box.x + 0.5f * box.w;
                    c.cy = box.y + 0.5f * box.h;
                    c.w = box.w;
                    c.h = box.h;
                    c.origIdx = static_cast<int>( i );
                    c.hp = b.hp;
                    c.typeVal = b.typeVal;
                    sumX += c.cx;
                    lowest = ( std::min )( lowest, box.bottom() );
                    top = ( std::max )( top, box.top() );
                    if ( BrickMechanics::roleForType( b.typeVal ) == BrickMechanics::BrickRole::CompositeArmor || b.hp > 1u )
                        ++t.armoredCount;
                    ++t.count;
                }
            }
            if ( t.count > 0u )
            {
                t.meanX = sumX / static_cast<float>( t.count );
                t.lowestY = lowest;
                t.topY = top;
            }
            else
            {
                t.meanX = 0.5f * cfg.width;
                t.lowestY = cfg.height - r;
                t.topY = cfg.height - r;
            }
        }

        inline float brickBaseValue( unsigned char typeVal, unsigned char hp, const TacticalWeights& w ) noexcept
        {
            switch ( BrickMechanics::roleForType( typeVal ) )
            {
                case BrickMechanics::BrickRole::ProtocolContainer:
                    return 160.0f;
                case BrickMechanics::BrickRole::CompositeArmor:
                    return ( hp <= 1u ) ? 125.0f * w.armorFinishWeight : 80.0f;
                case BrickMechanics::BrickRole::ReactiveCell:
                    return 110.0f;
                case BrickMechanics::BrickRole::EmAccelerator:
                    return ( hp <= 1u ) ? 95.0f : 65.0f;
                case BrickMechanics::BrickRole::Standard:
                    break;
            }
            return ( hp <= 1u ) ? 70.0f : 55.0f;
        }

        // Depth-capped RED blast flood-fill on fixed stack arrays, exact BrickMechanics::
        // resolveBlastChain() parity (the direct detonator is already destroyed). Memoized per
        // compact brick index for the duration of one planner call.
        inline BlastEval evalBlast(
            const BrickTable& t,
            std::size_t srcIdx,
            const TacticalWeights& w,
            float chainWeight,
            BlastCache& cache ) noexcept
        {
            if ( srcIdx >= t.count )
                return BlastEval { 0.0f, 0, false };
            if ( cache[ srcIdx ].score >= 0.0f )
                return cache[ srcIdx ];

            const std::size_t n = t.count;
            std::array<unsigned char, kMaxBricks> simHp {};
            std::array<unsigned char, kMaxBricks> alive {};
            std::array<unsigned char, kMaxBricks> detonated {};
            std::array<std::uint16_t, kMaxBricks> qIdx {};
            std::array<unsigned char, kMaxBricks> qDepth {};
            for ( std::size_t i = 0u; i < n; ++i )
            {
                simHp[ i ] = t.items[ i ].hp;
                alive[ i ] = 1u;
            }

            std::size_t head = 0u;
            std::size_t tail = 0u;
            alive[ srcIdx ] = 0u;
            detonated[ srcIdx ] = 1u;
            qIdx[ tail ] = static_cast<std::uint16_t>( srcIdx );
            qDepth[ tail ] = 0u;
            ++tail;

            float value = 0.0f;
            int kills = 0;
            bool secondary = false;
            while ( head < tail )
            {
                const std::size_t s = qIdx[ head ];
                const unsigned int depth = qDepth[ head ];
                ++head;
                const CompactBrick& src = t.items[ s ];
                const float rangeX = ( std::max )( 1.0f, src.w ) * BrickMechanics::kBlastRangeScale;
                const float rangeY = ( std::max )( 1.0f, src.h ) * BrickMechanics::kBlastRangeScale;
                for ( std::size_t j = 0u; j < n; ++j )
                {
                    if ( j == s || alive[ j ] == 0u )
                        continue;
                    const float dx = std::fabs( t.items[ j ].cx - src.cx );
                    const float dy = std::fabs( t.items[ j ].cy - src.cy );
                    if ( !( dx <= rangeX && dy <= rangeY ) )
                        continue;
                    if ( simHp[ j ] > 1u )
                    {
                        --simHp[ j ];
                        value += 35.0f;
                    }
                    else
                    {
                        simHp[ j ] = 0u;
                        alive[ j ] = 0u;
                        ++kills;
                        value += brickBaseValue( t.items[ j ].typeVal, 1u, w );
                        if ( BrickMechanics::roleForType( t.items[ j ].typeVal ) == BrickMechanics::BrickRole::ReactiveCell &&
                             depth < BrickMechanics::kMaxChainDepth &&
                             detonated[ j ] == 0u &&
                             tail < kMaxBricks )
                        {
                            detonated[ j ] = 1u;
                            secondary = true;
                            qIdx[ tail ] = static_cast<std::uint16_t>( j );
                            qDepth[ tail ] = static_cast<unsigned char>( depth + 1u );
                            ++tail;
                        }
                    }
                }
            }

            BlastEval out {};
            out.score = ( value + ( secondary ? 120.0f : 0.0f ) ) * chainWeight;
            out.kills = kills;
            out.secondary = secondary;
            cache[ srcIdx ] = out;
            return out;
        }

        // Slab test of the ray o + t * d against an expanded brick box: entry t in (kRayEps, tLimit).
        // A zero direction component never divides: it becomes a containment check on that axis.
        // A ray segment with its slab reciprocals precomputed once (the per-brick slab test then
        // needs no division). A near-zero component marks that axis as parallel.
        struct RaySlab
        {
            Vec2 o;
            Vec2 inv;
            bool flatX { false };
            bool flatY { false };
        };

        inline RaySlab makeRaySlab( const Vec2& o, const Vec2& d ) noexcept
        {
            RaySlab r {};
            r.o = o;
            r.flatX = std::fabs( d.x ) <= kRayEps;
            r.flatY = std::fabs( d.y ) <= kRayEps;
            r.inv.x = r.flatX ? 0.0f : 1.0f / d.x;
            r.inv.y = r.flatY ? 0.0f : 1.0f / d.y;
            return r;
        }

        inline bool rayVsBox( const RaySlab& ray, const CompactBrick& b, float tLimit, float& tOut ) noexcept
        {
            float tMin = 0.0f;
            float tMax = tLimit;
            if ( ray.flatX )
            {
                if ( ray.o.x < b.minX || ray.o.x > b.maxX )
                    return false;
            }
            else
            {
                float t1 = ( b.minX - ray.o.x ) * ray.inv.x;
                float t2 = ( b.maxX - ray.o.x ) * ray.inv.x;
                if ( t1 > t2 )
                    std::swap( t1, t2 );
                tMin = ( std::max )( tMin, t1 );
                tMax = ( std::min )( tMax, t2 );
                if ( tMin > tMax )
                    return false;
            }
            if ( ray.flatY )
            {
                if ( ray.o.y < b.minY || ray.o.y > b.maxY )
                    return false;
            }
            else
            {
                float t1 = ( b.minY - ray.o.y ) * ray.inv.y;
                float t2 = ( b.maxY - ray.o.y ) * ray.inv.y;
                if ( t1 > t2 )
                    std::swap( t1, t2 );
                tMin = ( std::max )( tMin, t1 );
                tMax = ( std::min )( tMax, t2 );
                if ( tMin > tMax )
                    return false;
            }
            if ( tMin <= kRayEps )
                return false; // origin inside or behind: not a forward entry
            tOut = tMin;
            return true;
        }

        // rayVsBox tests the expanded AABB; the exact Minkowski sum of a box and a disc has rounded
        // corners (stepBall resolves contacts against the closest box point). Given an AABB entry
        // at tEntry, returns false when the entry lies in a corner square and the ray misses that
        // corner's circle (by convexity it then misses the rounded box entirely); otherwise tOut is
        // the exact entry. Kept out of the per-brick loop: only the nearest candidate is refined.
        inline bool refineRoundedEntry( const Vec2& o, const Vec2& d, const CompactBrick& b, float tEntry, float& tOut ) noexcept
        {
            tOut = tEntry;
            const float hw = 0.5f * b.w;
            const float hh = 0.5f * b.h;
            const float rad = 0.5f * ( b.maxX - b.minX ) - hw;
            const float px = o.x + d.x * tEntry;
            const float py = o.y + d.y * tEntry;
            if ( !( rad > 0.0f ) || !( std::fabs( px - b.cx ) > hw ) || !( std::fabs( py - b.cy ) > hh ) )
                return true;
            const float fx = o.x - ( ( px < b.cx ) ? b.cx - hw : b.cx + hw );
            const float fy = o.y - ( ( py < b.cy ) ? b.cy - hh : b.cy + hh );
            const float a = d.x * d.x + d.y * d.y;
            const float hb = fx * d.x + fy * d.y;
            const float c = fx * fx + fy * fy - rad * rad;
            const float disc = hb * hb - a * c;
            if ( !( a > 0.0f ) || disc < 0.0f )
                return false;
            const float tc = ( -hb - std::sqrt( disc ) ) / a;
            if ( !( tc > kRayEps ) )
                return false;
            tOut = ( std::max )( tEntry, tc );
            return true;
        }

        inline constexpr int kMaxPierceHits = 4;

        struct TraceResult
        {
            std::array<int, kMaxPierceHits> hits { { -1, -1, -1, -1 } }; // compact indices, nearest first
            int hitCount { 0 };
            float firstHitDist { 0.0f };
            int wallBounces { 0 };
            bool reachesRoof { false };
            bool roofDownHit { false };
        };

        // Traces a launch ray through side-wall bounces (at most kMaxRayWallBounces) and one
        // reflected downward segment after a ceiling hit. Without pierce the ray stops at the
        // first occluding brick; with pierce it collects up to kMaxPierceHits bricks.
        inline TraceResult traceRay(
            Vec2 o,
            Vec2 d,
            const BrickTable& t,
            const Shapes::Physics::ArenaConfig& cfg,
            float r,
            bool pierce ) noexcept
        {
            TraceResult res {};
            const float minX = r;
            const float maxX = ( std::max )( r, cfg.width - r );
            const float ceilY = cfg.height - r;
            const float openLimit = 4.0f * ( std::fabs( cfg.width ) + std::fabs( cfg.height ) ) + 1.0f;
            float travelled = 0.0f;
            bool downward = false;

            for ( int seg = 0; seg < kMaxRayWallBounces + 2; ++seg )
            {
                float tSide = kInf;
                if ( d.x > kRayEps )
                    tSide = ( std::max )( 0.0f, ( maxX - o.x ) / d.x );
                else if ( d.x < -kRayEps )
                    tSide = ( std::max )( 0.0f, ( minX - o.x ) / d.x );
                const float tCeil = ( !downward && d.y > kRayEps ) ? ( std::max )( 0.0f, ( ceilY - o.y ) / d.y ) : kInf;
                const float tWall = ( std::min )( tSide, tCeil );
                const bool open = !std::isfinite( tWall );
                const float tLimit = open ? openLimit : tWall;
                const RaySlab slab = makeRaySlab( o, d );

                if ( !pierce )
                {
                    // Nearest expanded-AABB entry first, then the rounded-corner refinement of that
                    // single winner. A corner miss excludes the brick; a corner hit (entry pushed
                    // later) lowers the limit and rescans for anything entering before it.
                    float best = tLimit;
                    int bestK = -1;
                    std::array<int, 4> skip { { -1, -1, -1, -1 } };
                    int skipCount = 0;
                    float limit = tLimit;
                    for ( int pass = 0; pass < 5; ++pass )
                    {
                        float tNear = limit;
                        int nearIdx = -1;
                        for ( std::size_t k = 0u; k < t.count; ++k )
                        {
                            float tk = 0.0f;
                            if ( rayVsBox( slab, t.items[ k ], tNear, tk ) && tk < tNear )
                            {
                                const int ki = static_cast<int>( k );
                                if ( ki == skip[ 0 ] || ki == skip[ 1 ] || ki == skip[ 2 ] || ki == skip[ 3 ] )
                                    continue;
                                tNear = tk;
                                nearIdx = ki;
                            }
                        }
                        if ( nearIdx < 0 )
                            break;
                        float exact = tNear;
                        const bool hit = refineRoundedEntry( o, d, t.items[ static_cast<std::size_t>( nearIdx ) ], tNear, exact );
                        if ( hit && !( exact > tNear ) )
                        {
                            best = exact;
                            bestK = nearIdx;
                            break;
                        }
                        if ( hit && exact < best )
                        {
                            best = exact;
                            bestK = nearIdx;
                            limit = exact;
                        }
                        if ( skipCount == 4 )
                            break;
                        skip[ static_cast<std::size_t>( skipCount++ ) ] = nearIdx;
                    }
                    if ( bestK >= 0 )
                    {
                        res.hits[ 0 ] = bestK;
                        res.hitCount = 1;
                        res.firstHitDist = travelled + best;
                        res.roofDownHit = downward;
                        return res;
                    }
                }
                else
                {
                    // Nearest (kMaxPierceHits - hitCount) hits on this segment, insertion-sorted.
                    const int slots = kMaxPierceHits - res.hitCount;
                    std::array<int, kMaxPierceHits> segIdx { { -1, -1, -1, -1 } };
                    std::array<float, kMaxPierceHits> segT { { kInf, kInf, kInf, kInf } };
                    int segCount = 0;
                    for ( std::size_t k = 0u; k < t.count; ++k )
                    {
                        // A brick already pierced on an earlier segment (before a roof or wall
                        // reflection) is never counted twice.
                        bool seen = false;
                        for ( int h = 0; h < res.hitCount; ++h )
                            seen = seen || res.hits[ static_cast<std::size_t>( h ) ] == static_cast<int>( k );
                        if ( seen )
                            continue;
                        float tk = 0.0f;
                        if ( !rayVsBox( slab, t.items[ k ], tLimit, tk ) ||
                             !refineRoundedEntry( o, d, t.items[ k ], tk, tk ) )
                            continue;
                        if ( segCount == slots && !( tk < segT[ static_cast<std::size_t>( slots - 1 ) ] ) )
                            continue;
                        int pos = ( segCount < slots ) ? segCount : slots - 1;
                        while ( pos > 0 && segT[ static_cast<std::size_t>( pos - 1 ) ] > tk )
                        {
                            segT[ static_cast<std::size_t>( pos ) ] = segT[ static_cast<std::size_t>( pos - 1 ) ];
                            segIdx[ static_cast<std::size_t>( pos ) ] = segIdx[ static_cast<std::size_t>( pos - 1 ) ];
                            --pos;
                        }
                        segT[ static_cast<std::size_t>( pos ) ] = tk;
                        segIdx[ static_cast<std::size_t>( pos ) ] = static_cast<int>( k );
                        if ( segCount < slots )
                            ++segCount;
                    }
                    for ( int i = 0; i < segCount; ++i )
                    {
                        if ( res.hitCount == 0 )
                        {
                            res.firstHitDist = travelled + segT[ static_cast<std::size_t>( i ) ];
                            res.roofDownHit = downward;
                        }
                        res.hits[ static_cast<std::size_t>( res.hitCount ) ] = segIdx[ static_cast<std::size_t>( i ) ];
                        ++res.hitCount;
                    }
                    if ( res.hitCount >= kMaxPierceHits )
                        return res;
                }

                if ( open )
                    return res;

                o = o + d * tWall;
                travelled += tWall;
                if ( tCeil <= tSide )
                {
                    // Ceiling: one reflected downward segment scores upper bricks from above.
                    res.reachesRoof = true;
                    d.y = -d.y;
                    o.y = ( std::min )( o.y, ceilY );
                    downward = true;
                }
                else
                {
                    if ( downward || res.wallBounces >= kMaxRayWallBounces )
                        return res;
                    // Side wall: always a horizontal reflection (the next segment reaches the
                    // ceiling naturally when the ray is already above the bricks).
                    d.x = -d.x;
                    o.x = clampSafe( o.x, minX, maxX );
                    ++res.wallBounces;
                }
            }
            return res;
        }

        // True when, after the hit brick is gone, no other alive brick covers its column above it.
        inline bool opensColumn( const BrickTable& t, std::size_t idx ) noexcept
        {
            const CompactBrick& h = t.items[ idx ];
            const float lo = h.cx - 0.5f * h.w;
            const float hi = h.cx + 0.5f * h.w;
            for ( std::size_t j = 0u; j < t.count; ++j )
            {
                if ( j == idx )
                    continue;
                const CompactBrick& o = t.items[ j ];
                if ( !( o.cy > h.cy ) )
                    continue;
                const float oLo = o.cx - 0.5f * o.w;
                const float oHi = o.cx + 0.5f * o.w;
                if ( oLo < hi - 0.5f && oHi > lo + 0.5f )
                    return false;
            }
            return true;
        }

        struct ScoreSetup
        {
            const BrickTable* table { nullptr };
            const Shapes::Physics::ArenaConfig* cfg { nullptr };
            BlastCache* cache { nullptr };
            TacticalWeights weights {};
            float radius { 8.0f };
            float chainWeight { 1.35f };
            float skillWeight { 0.35f };
            unsigned int dryBounces { 0u };
            bool pierce { false };
        };

        // Scores one launch ray (origin at the ball center on the paddle top, unit direction).
        // allowSkill: the bounce may be a Skill Shot (paddle bounces only, not Mag-Lock release).
        inline ShotCandidate scoreRay(
            const ScoreSetup& s,
            const Vec2& origin,
            const Vec2& dir,
            float uEff,
            float moveDist,
            bool allowSkill ) noexcept
        {
            const BrickTable& t = *s.table;
            const Shapes::Physics::ArenaConfig& cfg = *s.cfg;
            ShotCandidate c {};
            c.u = uEff;

            const TraceResult tr = traceRay( origin, dir, t, cfg, s.radius, s.pierce );
            c.wallBounces = tr.wallBounces;
            c.reachesRoof = tr.reachesRoof;

            float score = 0.0f;
            for ( int i = 0; i < tr.hitCount; ++i )
            {
                const std::size_t k = static_cast<std::size_t>( tr.hits[ static_cast<std::size_t>( i ) ] );
                const CompactBrick& b = t.items[ k ];
                const bool destroyed = s.pierce || b.hp <= 1u;
                score += brickBaseValue( b.typeVal, s.pierce ? static_cast<unsigned char>( 1u ) : b.hp, s.weights );
                if ( destroyed &&
                     BrickMechanics::roleForType( b.typeVal ) == BrickMechanics::BrickRole::ReactiveCell )
                {
                    const BlastEval be = evalBlast( t, k, s.weights, s.chainWeight, *s.cache );
                    score += be.score;
                    c.blastKills += be.kills;
                    c.secondaryChain = c.secondaryChain || be.secondary;
                }
            }
            if ( tr.hitCount > 0 )
            {
                const std::size_t first = static_cast<std::size_t>( tr.hits[ 0 ] );
                c.firstBrickIdx = t.items[ first ].origIdx;
                if ( ( s.pierce || t.items[ first ].hp <= 1u ) && opensColumn( t, first ) )
                {
                    c.opensRoofColumn = true;
                    score += 85.0f * s.weights.tunnelWeight;
                }
            }
            // In a dry-bounce loop an empty roof ricochet is not progress: only a roof shot that
            // also hits a brick keeps its bonus there.
            if ( tr.reachesRoof && ( tr.hitCount > 0 || s.dryBounces < 2u ) )
                score += 220.0f * s.weights.tunnelWeight + ( tr.roofDownHit ? 55.0f : 0.0f );

            const float absU = std::fabs( uEff );
            if ( allowSkill && s.dryBounces == 0u && absU >= cfg.skillShotMinEdgeRatio )
            {
                const float span = ( std::max )( 0.05f, kMaxSafeU - cfg.skillShotMinEdgeRatio );
                const float ramp = clampSafe( ( absU - cfg.skillShotMinEdgeRatio ) / span, 0.0f, 1.0f );
                score += 110.0f * s.skillWeight * ramp;
            }

            if ( s.dryBounces < 2u )
            {
                const float hitDist = ( tr.hitCount > 0 ) ? tr.firstHitDist : 0.0f;
                score -= static_cast<float>( c.wallBounces ) * 28.0f + 0.04f * hitDist + 0.05f * moveDist;
                if ( absU < 0.08f )
                    score -= 35.0f;
            }
            if ( s.dryBounces >= 1u && absU < 0.15f )
                score -= 180.0f;
            if ( s.dryBounces >= 2u )
            {
                if ( c.wallBounces >= 1 )
                    score += 110.0f;
                if ( absU < 0.32f )
                    score -= 260.0f;
            }

            c.score = std::isfinite( score ) ? score : -1e30f;
            return c;
        }

        inline ScoreSetup makeScoreSetup(
            const BrickTable& table,
            const Shapes::Physics::ArenaConfig& cfg,
            BlastCache& cache,
            float radius,
            const RuntimeContext& ctx ) noexcept
        {
            ScoreSetup s {};
            s.table = &table;
            s.cfg = &cfg;
            s.cache = &cache;
            s.weights = sanitizeWeights( ctx.profile.weights );
            s.radius = radius;
            s.dryBounces = ctx.dryBounces;
            s.pierce = ctx.pierceActive;
            // Dry-bounce anti-loop: skill-shot and red-chain preferences are suppressed.
            s.chainWeight = ( ctx.dryBounces >= 1u ) ? 1.0f : s.weights.chainBlastWeight;
            s.skillWeight = ( ctx.dryBounces >= 1u ) ? 0.0f : s.weights.skillShotWeight;
            return s;
        }

        // Deterministic replacement rule shared by both planners (x87 / SSE2 parity).
        inline bool isBetter( float score, float moveDist, float absU, float bestScore, float bestMove, float bestAbsU ) noexcept
        {
            if ( score > bestScore + kScoreImproveEps )
                return true;
            if ( std::fabs( score - bestScore ) > kScoreImproveEps )
                return false;
            if ( moveDist < bestMove - 1e-3f )
                return true;
            return std::fabs( moveDist - bestMove ) <= 1e-3f && absU < bestAbsU - 1e-6f;
        }

        inline float sanitizedRadius( const Shapes::Physics::BallState& b ) noexcept
        {
            return ( std::isfinite( b.radius ) && b.radius > 0.0f ) ? b.radius : 8.0f;
        }

        inline bool ballFinite( const Shapes::Physics::BallState& b ) noexcept
        {
            return std::isfinite( b.center.x ) && std::isfinite( b.center.y ) &&
                   std::isfinite( b.vel.x ) && std::isfinite( b.vel.y );
        }

        inline bool paddleFinite( const Shapes::Physics::Aabb& p ) noexcept
        {
            return std::isfinite( p.x ) && std::isfinite( p.y ) && std::isfinite( p.w ) && std::isfinite( p.h );
        }
    } // namespace detail

    // Maps the Curator advice to bounded tactical weights. Inactive advice, Overheat and
    // dry-bounce anti-loop steering all override the Bio-AI modulation.
    inline Profile mapCuratorAdvice(
        const BioCurator::CuratorAdvice& advice,
        bool overheatActive,
        unsigned int dryBounces ) noexcept
    {
        if ( !advice.active )
            return Profile {};

        if ( overheatActive )
        {
            Profile p {};
            p.bioModulated = false;
            p.weights.safetyMarginSec = 0.28f;
            p.weights.capsuleChaseWeight = 0.35f;
            p.weights.riskyCapsuleAppetite = -0.80f;
            p.weights.skillShotWeight = 0.0f;
            return p;
        }

        if ( dryBounces >= 2u )
            return Profile {};

        TacticalWeights w {};
        const float p = std::isfinite( advice.stagePressureBias ) ? std::clamp( advice.stagePressureBias, -1.0f, 1.0f ) : 0.0f;

        switch ( advice.protocolBias )
        {
            case BioCurator::ProtocolBias::Escalate:
                w.riskyCapsuleAppetite += 0.45f;
                w.skillShotWeight += 0.20f;
                w.chainBlastWeight += 0.20f;
                w.safetyMarginSec -= 0.02f;
                break;
            case BioCurator::ProtocolBias::Stabilize:
                w.riskyCapsuleAppetite -= 0.75f;
                w.skillShotWeight -= 0.25f;
                w.capsuleChaseWeight += 0.15f;
                w.safetyMarginSec += 0.07f;
                break;
            case BioCurator::ProtocolBias::Neutral:
                break;
        }

        switch ( advice.robotTactic )
        {
            case BioCurator::RobotTacticHint::SkillShot:
                w.skillShotWeight += 0.35f;
                w.tunnelWeight += 0.15f;
                break;
            case BioCurator::RobotTacticHint::RedPriority:
                w.chainBlastWeight += 0.55f;
                w.armorFinishWeight += 0.10f;
                break;
            case BioCurator::RobotTacticHint::Hold:
                w.safetyMarginSec += 0.03f;
                w.skillShotWeight -= 0.10f;
                break;
        }

        switch ( advice.dominantModulator )
        {
            case BioCurator::ModulatorHint::Dopamine:
                w.chainBlastWeight += 0.15f;
                w.riskyCapsuleAppetite += 0.20f;
                w.skillShotWeight += 0.10f;
                break;
            case BioCurator::ModulatorHint::Serotonin:
                w.tunnelWeight += 0.25f;
                w.armorFinishWeight += 0.20f;
                w.safetyMarginSec += 0.03f;
                break;
            case BioCurator::ModulatorHint::Noradrenaline:
                w.safetyMarginSec += 0.04f;
                w.capsuleChaseWeight += 0.20f;
                w.riskyCapsuleAppetite -= 0.20f;
                break;
            case BioCurator::ModulatorHint::Endocannabinoid:
                w.riskyCapsuleAppetite -= 0.30f;
                w.skillShotWeight -= 0.15f;
                w.safetyMarginSec += 0.03f;
                break;
            case BioCurator::ModulatorHint::None:
                break;
        }

        w.chainBlastWeight += 0.15f * p;
        w.tunnelWeight += 0.10f * p;
        w.riskyCapsuleAppetite += 0.20f * p;
        w.safetyMarginSec -= 0.02f * p;

        Profile out {};
        out.weights = detail::sanitizeWeights( w );
        out.bioModulated = true;
        return out;
    }

    // Chooses where the paddle center should go this tick: the best scored shot at the predicted
    // landing point, a safe capsule detour, an active dodge of a risky capsule, or an upward
    // pre-position. Ball survival always dominates every capsule decision.
    inline TacticalDecision computeTacticalTarget(
        const Shapes::Physics::BallState&   primaryBall,
        const Shapes::Physics::Aabb&        paddle,
        const Shapes::Physics::BrickItem*   bricks,
        std::size_t                 brickCount,
        const CapsuleView*          capsules,
        std::size_t                 capsuleCount,
        const Shapes::Physics::ArenaConfig& cfg,
        const RuntimeContext&       ctx ) noexcept
    {
        using detail::clampSafe;
        using Shapes::Physics::Vec2;

        TacticalDecision decision {};
        const float halfW = ( std::max )( 0.5f * detail::finiteOr( paddle.w, 2.0f ), 1.0f );
        const float minCenter = halfW;
        const float maxCenter = ( std::max )( minCenter, detail::finiteOr( cfg.width, 2.0f * halfW ) - halfW );
        const float curCenterX = clampSafe( detail::finiteOr( paddle.x, 0.0f ) + halfW, minCenter, maxCenter );
        decision.targetCenterX = curCenterX;
        if ( !detail::ballFinite( primaryBall ) || !detail::paddleFinite( paddle ) ||
             !std::isfinite( cfg.width ) || !std::isfinite( cfg.height ) )
            return decision;

        const float r = detail::sanitizedRadius( primaryBall );
        Shapes::Physics::BallState ball = primaryBall;
        ball.radius = r;
        const float paddleTopY = paddle.top() + r;
        const float vEff = ( std::max )( detail::finiteOr( cfg.paddleMaxSpeed, 1.0f ), 1.0f );

        detail::BrickTable table {};
        detail::buildBrickTable( bricks, brickCount, r, cfg, table );
        detail::BlastCache cache {};
        const detail::ScoreSetup setup = detail::makeScoreSetup( table, cfg, cache, r, ctx );
        const TacticalWeights& weights = setup.weights;

        const bool descending = ( ball.vel.y < -kRayEps );
        float timeToLand = 0.0f;
        float returnAnchorX = 0.0f; // assigned on both branches below
        float nominalX = 0.0f;      // assigned on both branches below
        float landX = ball.center.x;

        if ( descending )
        {
            landX = Shapes::Physics::predictBallLandingX( ball, paddleTopY, cfg );
            const float maxRad = glm::radians( detail::finiteOr( cfg.maxPaddleBounceDeg, 60.0f ) );

            ShotCandidate best {};
            float bestDesired = clampSafe( landX, minCenter, maxCenter );
            float bestMove = detail::kInf;
            float bestAbsU = detail::kInf;
            bool anyBrickHit = false;

            const float tti = ( ball.center.y > paddleTopY ) ? ( ball.center.y - paddleTopY ) / ( -ball.vel.y ) : 0.0f;
            for ( std::size_t k = 0u; k < kCandidateAngles; ++k )
            {
                const float uK = -kMaxSafeU + 0.08f * static_cast<float>( k );
                float desired = clampSafe( landX - uK * halfW, minCenter, maxCenter );
                desired = clampSafe( desired, landX - kMaxSafeU * halfW, landX + kMaxSafeU * halfW );
                desired = clampSafe( desired, minCenter, maxCenter );
                const float uEff = clampSafe( ( landX - desired ) / halfW, -1.0f, 1.0f );
                const float theta = uEff * maxRad;
                const Vec2 dir { std::sin( theta ), std::cos( theta ) };
                const float moveDist = std::fabs( desired - curCenterX );

                ShotCandidate c = detail::scoreRay( setup, Vec2 { landX, paddleTopY }, dir, uEff, moveDist, true );
                // Overheat (no emergency snap): an unreachable aim point is never worth a breach.
                if ( !ctx.allowEmergencyCatch && moveDist / vEff > tti - 0.02f )
                    c.score -= 300.0f;
                anyBrickHit = anyBrickHit || c.firstBrickIdx >= 0;

                if ( detail::isBetter( c.score, moveDist, std::fabs( uEff ), best.score, bestMove, bestAbsU ) )
                {
                    best = c;
                    bestDesired = desired;
                    bestMove = moveDist;
                    bestAbsU = std::fabs( uEff );
                }
            }

            if ( ctx.dryBounces >= 2u && ( !anyBrickHit || ctx.dryBounces >= 4u ) )
            {
                // Deterministic alternating bank angle breaks any stalemate: no brick in sight, or
                // the predicted hits keep missing (e.g. a lone brick in a ceiling corner).
                // Sign alternates every bounce; the magnitude walks a golden-ratio (Weyl) sequence,
                // which never repeats, so the ball cannot lock into a periodic orbit around a target.
                const unsigned int step = ctx.dryBounces - 2u;
                const float sign = ( ( step % 2u ) == 0u ) ? 1.0f : -1.0f;
                const double phase = 0.6180339887498949 * static_cast<double>( step % 4096u );
                const float frac = static_cast<float>( phase - std::floor( phase ) );
                const float mag = ( std::min )( kMaxSafeU, 0.30f + ( kMaxSafeU - 0.30f ) * frac );
                float desired = clampSafe( landX - sign * mag * halfW, minCenter, maxCenter );
                desired = clampSafe( desired, landX - kMaxSafeU * halfW, landX + kMaxSafeU * halfW );
                desired = clampSafe( desired, minCenter, maxCenter );
                bestDesired = desired;
                best = ShotCandidate {};
                best.u = clampSafe( ( landX - desired ) / halfW, -1.0f, 1.0f );
            }

            decision.bestShot = best;
            decision.chosenU = best.u;
            decision.targetCenterX = bestDesired;
            decision.mode = DecisionMode::TrackBallAim;

            timeToLand = ( ball.center.y <= paddleTopY ) ? 0.0f : tti;
            returnAnchorX = bestDesired;
            nominalX = bestDesired;
        }
        else
        {
            const float spd = ( std::max )( std::hypot( ball.vel.x, ball.vel.y ),
                                            ( std::max )( detail::finiteOr( cfg.minSpeed, 1.0f ), 1.0f ) );
            const float yTurn = ( std::max )( ball.center.y, table.lowestY - r );
            const float tUpMin = ( ctx.activeBallCount > 1u ) ? 0.0f : ( std::max )( 0.0f, yTurn - ball.center.y ) / spd;
            const float tDownMin = ( std::max )( 0.0f, yTurn - paddleTopY ) / spd;
            timeToLand = tUpMin + tDownMin;

            const float preX = clampSafe( glm::mix( ball.center.x, table.meanX, 0.45f ), minCenter, maxCenter );
            returnAnchorX = clampSafe( ball.center.x, minCenter, maxCenter );
            nominalX = preX;
            decision.targetCenterX = preX;
            decision.mode = DecisionMode::PrePositionUpward;
        }

        if ( capsules == nullptr || !( timeToLand > 0.0f ) )
            return decision;

        const float margin =
            ( !descending ? kUpwardMarginSec
                          : ( !ctx.allowEmergencyCatch ? ( std::max )( weights.safetyMarginSec, kOverheatMarginSec )
                                                       : weights.safetyMarginSec ) ) +
            ( ctx.activeBallCount > 1u ? kMultiballMarginAdd : 0.0f );

        const std::size_t capCount = ( std::min )( capsuleCount, kMaxCapsules );

        // 1. Safe interception (beneficial capsules, and risky ones when the appetite is positive).
        float bestUtility = -detail::kInf;
        float bestCatchX = curCenterX;
        bool haveCatch = false;
        for ( std::size_t i = 0u; i < capCount; ++i )
        {
            const CapsuleView& c = capsules[ i ];
            if ( c.kind == AiProtocols::ProtocolKind::None || !std::isfinite( c.vy ) || !( c.vy > kRayEps ) ||
                 !std::isfinite( c.x ) || !std::isfinite( c.y ) || !std::isfinite( c.w ) || !std::isfinite( c.h ) )
                continue;

            float utility = 0.0f;
            const bool risky = AiProtocols::isRiskyProtocol( c.kind );
            if ( c.kind == AiProtocols::ProtocolKind::Split )
            {
                utility = ( ctx.activeBallCount < AiProtocols::kMaxBalls ? 120.0f : 10.0f ) * weights.capsuleChaseWeight;
            }
            else if ( c.kind == AiProtocols::ProtocolKind::MagLock )
            {
                utility = ( weights.riskyCapsuleAppetite < 0.0f ? 140.0f : 110.0f ) * weights.capsuleChaseWeight;
            }
            else if ( risky )
            {
                if ( weights.riskyCapsuleAppetite <= 0.0f )
                    continue; // never chased: a candidate for the active dodge below
                utility = ( 40.0f + 90.0f * weights.riskyCapsuleAppetite ) * weights.capsuleChaseWeight;
                if ( c.kind == AiProtocols::ProtocolKind::OverheatPierce && table.armoredCount >= 3 )
                    utility += 35.0f;
            }
            else
            {
                continue;
            }

            const float tEnter = ( std::max )( 0.0f, ( c.y - paddle.top() ) / c.vy );
            const float tExit = ( ( c.y + c.h ) - paddle.bottom() ) / c.vy;
            if ( !( tExit > 0.0f ) )
                continue;

            const float halfSpan = ( std::max )( 0.0f, 0.5f * ( paddle.w + c.w ) - kCapsuleCatchInset );
            const float lo = ( std::max )( minCenter, c.x - halfSpan );
            const float hi = ( std::min )( maxCenter, c.x + halfSpan );
            if ( lo > hi )
                continue; // unreachable along the wall
            const float catchX = std::clamp( returnAnchorX, lo, hi );

            const float tToCap = std::fabs( catchX - curCenterX ) / vEff;
            if ( tToCap > tExit - 0.02f )
                continue;
            const float tCatch = ( std::max )( tToCap, tEnter );
            const float tReturn = std::fabs( returnAnchorX - catchX ) / vEff;
            if ( !( tCatch + tReturn + margin <= timeToLand ) )
                continue;

            const float u = utility - 25.0f * tCatch;
            if ( !haveCatch || u > bestUtility + kScoreImproveEps )
            {
                haveCatch = true;
                bestUtility = u;
                bestCatchX = catchX;
            }
        }
        if ( haveCatch )
        {
            decision.targetCenterX = bestCatchX;
            decision.mode = DecisionMode::InterceptCapsule;
            return decision;
        }

        // 2. Active dodge of risky capsules that would land on the nominal paddle position.
        if ( weights.riskyCapsuleAppetite < 0.0f )
        {
            for ( std::size_t i = 0u; i < capCount; ++i )
            {
                const CapsuleView& c = capsules[ i ];
                if ( !AiProtocols::isRiskyProtocol( c.kind ) || !std::isfinite( c.vy ) || !( c.vy > kRayEps ) ||
                     !std::isfinite( c.x ) || !std::isfinite( c.y ) || !std::isfinite( c.w ) || !std::isfinite( c.h ) )
                    continue;
                const float tEnter = ( std::max )( 0.0f, ( c.y - paddle.top() ) / c.vy );
                const float tExit = ( ( c.y + c.h ) - paddle.bottom() ) / c.vy;
                if ( !( tExit > 0.0f ) || tEnter > timeToLand )
                    continue;
                const float clear = 0.5f * ( paddle.w + c.w ) + kCapsuleDodgeMargin;
                if ( !( std::fabs( c.x - nominalX ) < clear ) )
                    continue;

                const float xL = c.x - clear;
                const float xR = c.x + clear;
                const bool okL = xL >= minCenter;
                const bool okR = xR <= maxCenter;
                if ( !okL && !okR )
                    continue;
                float xDodge = xL;
                if ( okL && okR )
                    xDodge = ( std::fabs( xL - nominalX ) <= std::fabs( xR - nominalX ) ) ? xL : xR;
                else if ( okR )
                    xDodge = xR;

                const float tToDodge = std::fabs( xDodge - curCenterX ) / vEff;
                const bool catchesWhileDodging =
                    descending && std::fabs( xDodge - landX ) <= kMaxSafeU * halfW && tToDodge <= timeToLand;
                const bool returnsInTime =
                    ( std::max )( tExit, tToDodge ) + std::fabs( returnAnchorX - xDodge ) / vEff + margin <= timeToLand;
                if ( catchesWhileDodging || returnsInTime )
                {
                    decision.targetCenterX = xDodge;
                    decision.mode = DecisionMode::DodgeRiskyCapsule;
                    return decision;
                }
                // Otherwise: abort the dodge, the ball always wins.
            }
        }

        return decision;
    }

    // Mag-Lock hold: sweeps the reachable paddle positions with the fixed launch vector and
    // aims the release at the best-scoring target (the release timing itself is unchanged).
    inline TacticalDecision computeMagLockAimTarget(
        const Shapes::Physics::BallState&   lockedBall,
        const Shapes::Physics::Vec2&        magLaunchVel,
        float                       magOffsetX,
        float                       remainingHoldSec,
        const Shapes::Physics::Aabb&        paddle,
        const Shapes::Physics::BrickItem*   bricks,
        std::size_t                 brickCount,
        const Shapes::Physics::ArenaConfig& cfg,
        const RuntimeContext&       ctx ) noexcept
    {
        using detail::clampSafe;
        using Shapes::Physics::Vec2;

        TacticalDecision decision {};
        decision.mode = DecisionMode::AimMagLocked;
        const float pw = ( std::isfinite( paddle.w ) && paddle.w > 0.0f ) ? paddle.w : 2.0f;
        const float maxLeft = ( std::max )( 0.0f, detail::finiteOr( cfg.width, pw ) - pw );
        const float curX = clampSafe( detail::finiteOr( paddle.x, 0.0f ), 0.0f, maxLeft );
        decision.targetCenterX = curX + 0.5f * pw;
        decision.magAligned = true;
        if ( !detail::paddleFinite( paddle ) || !std::isfinite( magLaunchVel.x ) || !std::isfinite( magLaunchVel.y ) ||
             !std::isfinite( cfg.width ) || !std::isfinite( cfg.height ) )
            return decision;

        const float r = detail::sanitizedRadius( lockedBall );
        const float vEff = ( std::max )( detail::finiteOr( cfg.paddleMaxSpeed, 1.0f ), 1.0f );
        const float tRem = ( std::max )( 0.0f, detail::finiteOr( remainingHoldSec, 0.0f ) );
        const float dxMax = vEff * ( std::max )( 0.0f, tRem - 0.02f );
        const float lo = clampSafe( curX - dxMax, 0.0f, maxLeft );
        const float hi = clampSafe( curX + dxMax, lo, maxLeft );

        // Same launch direction as ShapesManager::releaseMagLockedBalls().
        Vec2 v = Shapes::Physics::detail::enforceMinVerticalSlope( magLaunchVel, detail::finiteOr( cfg.minAbsSinAngle, 0.1736f ) );
        v.y = std::fabs( v.y );
        const Vec2 dir = Shapes::Physics::normalizeSafe( v, { 0.35f, 0.93f } );
        const float maxRad = ( std::max )( glm::radians( detail::finiteOr( cfg.maxPaddleBounceDeg, 60.0f ) ), 0.1f );
        const float uEq = std::atan2( dir.x, dir.y ) / maxRad;

        detail::BrickTable table {};
        detail::buildBrickTable( bricks, brickCount, r, cfg, table );
        detail::BlastCache cache {};
        const detail::ScoreSetup setup = detail::makeScoreSetup( table, cfg, cache, r, ctx );

        const float paddleTopY = paddle.top() + r;
        const float offX = detail::finiteOr( magOffsetX, 0.5f * pw );
        const float maxBallX = ( std::max )( r, cfg.width - r );

        ShotCandidate best {};
        float bestLeft = curX;
        float bestMove = detail::kInf;
        float bestAbsU = detail::kInf;
        for ( std::size_t i = 0u; i <= kMagSweepSamples; ++i )
        {
            // kMagSweepSamples uniform samples across [lo, hi] plus the current position.
            const float xPaddle = ( i == kMagSweepSamples )
                ? curX
                : ( ( kMagSweepSamples > 1u )
                        ? lo + ( hi - lo ) * static_cast<float>( i ) / static_cast<float>( kMagSweepSamples - 1u )
                        : lo );
            const float ballX = clampSafe( xPaddle + offX, r, maxBallX );
            const float moveDist = std::fabs( xPaddle - curX );
            const ShotCandidate c = detail::scoreRay( setup, Vec2 { ballX, paddleTopY }, dir, uEq, moveDist, false );
            if ( detail::isBetter( c.score, moveDist, 0.0f, best.score, bestMove, bestAbsU ) )
            {
                best = c;
                bestLeft = xPaddle;
                bestMove = moveDist;
                bestAbsU = 0.0f;
            }
        }

        decision.bestShot = best;
        decision.chosenU = uEq;
        decision.targetCenterX = bestLeft + 0.5f * pw;
        decision.magAligned = std::fabs( bestLeft - curX ) <= 2.0f;
        return decision;
    }

    // Moves the robot paddle toward the decision target with the emergency catch guarantee: the
    // last-moment snap always goes under the ball, never to a capsule or dodge position.
    inline void updateTacticalRobotPaddle(
        Shapes::Physics::PaddleState&       paddle,
        const Shapes::Physics::BallState&   primaryBall,
        const TacticalDecision&     decision,
        float                       dtSec,
        const Shapes::Physics::ArenaConfig& cfg,
        bool                        allowEmergencyCatch ) noexcept
    {
        if ( !std::isfinite( dtSec ) || dtSec <= 0.0f || !detail::paddleFinite( paddle.box ) )
            return;

        const float halfW = 0.5f * paddle.box.w;
        const float maxLeft = ( std::max )( 0.0f, detail::finiteOr( cfg.width, paddle.box.w ) - paddle.box.w );
        const float targetCenter = std::isfinite( decision.targetCenterX ) ? decision.targetCenterX : paddle.box.x + halfW;
        const float targetLeft = detail::clampSafe( targetCenter - halfW, 0.0f, maxLeft );

        const float speedBoost = allowEmergencyCatch ? 1.6f : 1.0f;
        const float maxStep = ( ( std::max )( detail::finiteOr( cfg.paddleMaxSpeed, 0.0f ), 0.0f ) * speedBoost ) * dtSec;
        const float diff = targetLeft - paddle.box.x;
        if ( std::fabs( diff ) <= maxStep )
            paddle.box.x = targetLeft;
        else
            paddle.box.x += ( diff > 0.0f ? maxStep : -maxStep );

        if ( allowEmergencyCatch && detail::ballFinite( primaryBall ) )
        {
            const float r = detail::sanitizedRadius( primaryBall );
            const float paddleTopY = paddle.box.top() + r;
            if ( primaryBall.vel.y < -kRayEps && primaryBall.center.y > paddleTopY )
            {
                const float tti = ( primaryBall.center.y - paddleTopY ) / ( -primaryBall.vel.y );
                if ( tti <= 0.08f )
                {
                    if ( decision.mode == DecisionMode::TrackBallAim )
                    {
                        paddle.box.x = targetLeft;
                    }
                    else
                    {
                        Shapes::Physics::BallState b = primaryBall;
                        b.radius = r;
                        const float landX = Shapes::Physics::predictBallLandingX( b, paddleTopY, cfg );
                        paddle.box.x = detail::clampSafe( landX - halfW, 0.0f, maxLeft );
                    }
                }
            }
        }

        paddle.box.x = detail::clampSafe( paddle.box.x, 0.0f, maxLeft );
        paddle.speed = 0.0f;
    }
} // namespace RobotTactics
