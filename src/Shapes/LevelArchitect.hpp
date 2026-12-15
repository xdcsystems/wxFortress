#pragma once

// LevelArchitect: procedural, guaranteed-playable fortress generation driven by the Bio-AI
// Curator's LevelGenome.
//
// Pure C++17, header-only, no wxWidgets / OpenGL / Brick.h / BioCore dependencies, so the
// headless ut_BallPhysics suite tests it at full speed.
//
// Pipeline: deterministic SplitMix64 synthesis of a left-right symmetric archetype silhouette,
// role assignment from the genome weights, then a monotonic repair pass that enforces every
// playability invariant checked by validate():
//   1. geometry & codes   rows in [5, 9], codes in 0..8, every row <= 800 px wide
//   2. live bricks        [24, min(85, maxEhpFor(level, stage))]
//   3. role quotas        RED in [4, 12], YELLOW in [3, 6] (lower half only), PURPLE share capped
//                         and never the majority of the bottom live row
//   4. ceiling channel    a path from the bottom row to the top row through empty, HALF, RED or
//                         1-HP cells
//   5. EHP budget         sum of initial HP <= maxEhpFor(level, stage)
// Stage 1 Level 1 is synthesized with 5 rows under the tighter calibration budget (24..28 live
// bricks by genome density, generationMaxEhp() = 32 EHP, RED <= 25%), trimmed without emptying a row.
// Later phases only ever turn HP > 1 bricks into AQUA, so they never break earlier invariants.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "BioCuratorBridge.hpp"
#include "BrickMechanics.hpp"

namespace LevelArchitect
{
    using Grid = std::vector<std::vector<int>>;

    // ---- Arena geometry (matches Brick::SizeOf and Bricks::loadGrid) ------------------------------
    inline constexpr float kArenaWidthPx = 800.0f;
    inline constexpr float kBrickWidthPx = 57.0f;
    inline constexpr float kHalfWidthPx = 28.5f;
    inline constexpr uint32_t kMaxCols = 14u;           // 14 * 57 = 798 px
    inline constexpr uint32_t kStaggeredFullCols = 13u; // 28.5 + 13 * 57 = 769.5 px
    inline constexpr uint32_t kMinRows = 5u;
    inline constexpr uint32_t kMaxRows = 9u;
    // Ball diameter: two passable cells of adjacent rows link only if they overlap this much.
    inline constexpr float kBallDiameterPx = 16.0f;

    // ---- Playability invariants -------------------------------------------------------------------
    inline constexpr uint32_t kMinLiveBricks = 24u;
    inline constexpr uint32_t kMaxLiveBricks = 85u;
    inline constexpr uint32_t kMinRed = 4u;
    inline constexpr uint32_t kMaxRed = 12u;
    inline constexpr uint32_t kMinYellow = 3u;
    inline constexpr uint32_t kMaxYellow = 6u;
    inline constexpr uint32_t kPurpleSharePercent = 15u;

    inline constexpr int kCodeNone = BrickMechanics::kTypeNone;
    inline constexpr int kCodeAqua = BrickMechanics::kTypeAqua;
    inline constexpr int kCodeRed = BrickMechanics::kTypeRed;
    inline constexpr int kCodeYellow = BrickMechanics::kTypeYellow;
    inline constexpr int kCodeGreen = BrickMechanics::kTypeGreen;
    inline constexpr int kCodeOrange = BrickMechanics::kTypeOrange;
    inline constexpr int kCodePurple = BrickMechanics::kTypePurple;
    inline constexpr int kCodeBlue = BrickMechanics::kTypeBlue;
    inline constexpr int kCodeHalf = BrickMechanics::kTypeHalf;

    enum class Archetype : uint8_t
    {
        Citadel = 0,        // Armored outer frame + inner core & flank doors
        TwinGates = 1,      // Two vertical bastions + central/flank ceiling lanes
        ReactorCore = 2,    // Central RED/YELLOW reactor ringed by armor + corner vents
        ChevronCascade = 3, // Angled V / inverted-V wave layers with optional HALF stagger
        Count = 4
    };

    struct LevelSpec
    {
        Grid grid; // row 0 = bottom brick row (matches Bricks::loadLevel)
        Archetype archetype { Archetype::Citadel };
        uint32_t liveBricks { 0 };
        uint32_t totalEhp { 0 };
        uint32_t redCount { 0 };
        uint32_t yellowCount { 0 };
        uint32_t purpleCount { 0 };
        uint32_t blueCount { 0 };
        bool hasCeilingChannel { false };
    };

    struct ValidationResult
    {
        bool valid { false };
        uint32_t liveBricks { 0 };
        uint32_t totalEhp { 0 };
        uint32_t maxEhp { 0 };
        uint32_t redCount { 0 };
        uint32_t yellowCount { 0 };
        uint32_t purpleCount { 0 };
        uint32_t blueCount { 0 };
        bool hasCeilingChannel { false };
        bool rowWidthsOk { false };
        bool purpleBottomSafe { false };
    };

    inline bool isLiveBrick( int code ) noexcept { return code >= 1 && code <= 7; }

    // Shared EHP ceiling for (level 1..5, stage 0..N). Safe for any input (clamps level to 1..5).
    inline uint32_t maxEhpFor( unsigned short level, unsigned short stage ) noexcept
    {
        const uint32_t safeLevel = std::clamp<uint32_t>( static_cast<uint32_t>( level ), 1u, 5u );
        const uint32_t clampedStage = ( std::min )( static_cast<uint32_t>( stage ), 4u );
        return std::clamp<uint32_t>( 55u + 15u * ( safeLevel - 1u ) + 8u * clampedStage, 45u, 135u );
    }

    inline uint32_t maxLiveFor( unsigned short level, unsigned short stage ) noexcept
    {
        return ( std::min )( kMaxLiveBricks, maxEhpFor( level, stage ) );
    }

    // Stage 1 Level 1 is the calibration level: generate() synthesizes it with 5 rows under a gentler
    // budget (24..28 live bricks scaled by the genome density, at most 32 EHP, about 40..55 s of play)
    // than the shared validation ceiling maxEhpFor( 1, 0 ).
    inline constexpr uint32_t kCalibrationMinLive = kMinLiveBricks;
    inline constexpr uint32_t kCalibrationMaxLive = 28u;
    inline constexpr uint32_t kCalibrationMaxEhp = 32u;
    inline constexpr uint32_t kCalibrationRedSharePercent = 25u;

    inline bool isCalibrationLevel( unsigned short level, unsigned short stage ) noexcept
    {
        return level <= 1u && stage == 0u;
    }

    // Synthesis budgets used by generate(); validate() keeps checking maxEhpFor() / maxLiveFor().
    inline uint32_t generationMaxEhp( unsigned short level, unsigned short stage ) noexcept
    {
        const uint32_t cap = maxEhpFor( level, stage );
        return isCalibrationLevel( level, stage ) ? ( std::min )( cap, kCalibrationMaxEhp ) : cap;
    }

    inline uint32_t generationMaxLive( unsigned short level, unsigned short stage ) noexcept
    {
        const uint32_t cap = maxLiveFor( level, stage );
        return isCalibrationLevel( level, stage ) ? ( std::min )( cap, kCalibrationMaxLive ) : cap;
    }

    namespace detail
    {
        // Deterministic SplitMix64 stream (no global state, identical on every platform).
        class SplitMix64
        {
            public:
                explicit SplitMix64( uint64_t seed ) noexcept : m_state( seed ) {}

                uint64_t next() noexcept
                {
                    m_state += 0x9E3779B97F4A7C15ull;
                    uint64_t z = m_state;
                    z = ( z ^ ( z >> 30 ) ) * 0xBF58476D1CE4E5B9ull;
                    z = ( z ^ ( z >> 27 ) ) * 0x94D049BB133111EBull;
                    return z ^ ( z >> 31 );
                }

                // [0, 1) with 53 random bits.
                double uniform() noexcept
                {
                    return static_cast<double>( next() >> 11 ) * ( 1.0 / 9007199254740992.0 );
                }

                // [0, n) for n > 0 (0 for n == 0).
                uint32_t below( uint32_t n ) noexcept
                {
                    return ( n == 0u ) ? 0u : static_cast<uint32_t>( next() % n );
                }

            private:
                uint64_t m_state;
        };

        struct Cell
        {
            uint32_t r { 0 };
            uint32_t i { 0 };
        };

        inline float sanitizeAxis( float v ) noexcept
        {
            return std::isfinite( v ) ? std::clamp( v, 0.0f, 1.0f ) : 0.5f;
        }

        inline BioCurator::LevelGenome sanitizeGenome( const BioCurator::LevelGenome& in ) noexcept
        {
            BioCurator::LevelGenome g = in;
            g.density = sanitizeAxis( in.density );
            g.armorRatio = sanitizeAxis( in.armorRatio );
            g.redClusterRatio = sanitizeAxis( in.redClusterRatio );
            g.purpleRatio = sanitizeAxis( in.purpleRatio );
            g.yellowRatio = sanitizeAxis( in.yellowRatio );
            g.tunnelOpenness = sanitizeAxis( in.tunnelOpenness );
            g.archetypeBias = sanitizeAxis( in.archetypeBias );
            return g;
        }

        inline uint32_t hpOf( int code, unsigned short stage ) noexcept
        {
            if ( !isLiveBrick( code ) )
                return 0u;
            return BrickMechanics::initialHpForType( static_cast<unsigned char>( code ), stage );
        }

        // Empty, HALF spacer, RED (detonates) or any 1-HP brick: the ball breaks through in one hit.
        inline bool isPassable( int code, unsigned short stage ) noexcept
        {
            return code == kCodeNone || code == kCodeHalf || code == kCodeRed || hpOf( code, stage ) == 1u;
        }

        inline float cellWidthPx( int code ) noexcept
        {
            return ( code == kCodeHalf ) ? kHalfWidthPx : kBrickWidthPx;
        }

        inline float rowWidthPx( const std::vector<int>& row ) noexcept
        {
            float w = 0.0f;
            for ( const int code : row )
                w += cellWidthPx( code );
            return w;
        }

        inline bool isStaggered( const std::vector<int>& row ) noexcept
        {
            return !row.empty() && row.front() == kCodeHalf;
        }

        // Left-right mirror of cell i (a staggered row mirrors its full cells around the HALF lead).
        inline std::size_t mirrorIndex( const std::vector<int>& row, std::size_t i ) noexcept
        {
            const std::size_t n = row.size();
            if ( n == 0u || i >= n )
                return i;
            if ( isStaggered( row ) )
                return ( i == 0u ) ? 0u : n - i;
            return n - 1u - i;
        }

        // Distance from the nearest side wall in cells (0 = edge, larger = toward the centre).
        inline uint32_t edgeDistance( const std::vector<int>& row, std::size_t i ) noexcept
        {
            const std::size_t n = row.size();
            if ( n == 0u || i >= n )
                return 0u;
            if ( isStaggered( row ) )
            {
                if ( i == 0u )
                    return 0u;
                return static_cast<uint32_t>( ( std::min )( i - 1u, n - 1u - i ) );
            }
            return static_cast<uint32_t>( ( std::min )( i, n - 1u - i ) );
        }

        inline uint32_t countLive( const Grid& g ) noexcept
        {
            uint32_t n = 0u;
            for ( const auto& row : g )
                for ( const int code : row )
                    n += isLiveBrick( code ) ? 1u : 0u;
            return n;
        }

        inline uint32_t countCode( const Grid& g, int code ) noexcept
        {
            uint32_t n = 0u;
            for ( const auto& row : g )
                for ( const int c : row )
                    n += ( c == code ) ? 1u : 0u;
            return n;
        }

        inline uint32_t totalEhpOf( const Grid& g, unsigned short stage ) noexcept
        {
            uint32_t total = 0u;
            for ( const auto& row : g )
                for ( const int code : row )
                    total += hpOf( code, stage );
            return total;
        }

        // Upward reachability from row 0 to the last row through passable cells. Same-row
        // neighbours link; cells of adjacent rows link only when their horizontal spans overlap by
        // at least the ball diameter (a staggered 28.5 px offset links, a 57 px diagonal step with
        // 0 px overlap does not). Arena space right of a row's last cell is empty: whole 57 px
        // cells, then any remainder at least one ball wide (the 30.5 px right gap of a staggered
        // row, mirroring its 28.5 px HALF lead on the left).
        inline bool hasCeilingChannel( const Grid& g, unsigned short stage )
        {
            if ( g.empty() )
                return false;

            struct Node
            {
                float x0;
                float x1;
                bool passable;
            };

            std::vector<std::vector<Node>> nodes( g.size() );
            for ( std::size_t r = 0; r < g.size(); ++r )
            {
                float x = 0.0f;
                for ( const int code : g[ r ] )
                {
                    const float w = cellWidthPx( code );
                    nodes[ r ].push_back( { x, x + w, isPassable( code, stage ) } );
                    x += w;
                }
                while ( x + kBrickWidthPx <= kArenaWidthPx + 1e-3f )
                {
                    nodes[ r ].push_back( { x, x + kBrickWidthPx, true } );
                    x += kBrickWidthPx;
                }
                if ( kArenaWidthPx - x >= kBallDiameterPx - 1e-3f )
                    nodes[ r ].push_back( { x, kArenaWidthPx, true } );
            }

            std::vector<std::vector<uint8_t>> seen( g.size() );
            for ( std::size_t r = 0; r < g.size(); ++r )
                seen[ r ].assign( nodes[ r ].size(), 0u );

            std::vector<Cell> stack;
            for ( std::size_t i = 0; i < nodes[ 0 ].size(); ++i )
            {
                if ( nodes[ 0 ][ i ].passable )
                {
                    seen[ 0 ][ i ] = 1u;
                    stack.push_back( { 0u, static_cast<uint32_t>( i ) } );
                }
            }

            const std::size_t lastRow = g.size() - 1u;
            while ( !stack.empty() )
            {
                const Cell c = stack.back();
                stack.pop_back();
                if ( c.r == lastRow )
                    return true;

                const Node& from = nodes[ c.r ][ c.i ];
                const std::size_t rLo = ( c.r == 0u ) ? 0u : c.r - 1u;
                const std::size_t rHi = ( std::min )( lastRow, static_cast<std::size_t>( c.r ) + 1u );
                for ( std::size_t r = rLo; r <= rHi; ++r )
                {
                    for ( std::size_t i = 0; i < nodes[ r ].size(); ++i )
                    {
                        const Node& to = nodes[ r ][ i ];
                        if ( seen[ r ][ i ] || !to.passable )
                            continue;
                        const bool sameRowNeighbour = ( r == c.r ) && ( i + 1u == c.i || c.i + 1u == i );
                        const float overlap = ( std::min )( from.x1, to.x1 ) - ( std::max )( from.x0, to.x0 );
                        const bool otherRowNeighbour = ( r != c.r ) && overlap >= kBallDiameterPx - 1e-3f;
                        if ( !sameRowNeighbour && !otherRowNeighbour )
                            continue;
                        seen[ r ][ i ] = 1u;
                        stack.push_back( { static_cast<uint32_t>( r ), static_cast<uint32_t>( i ) } );
                    }
                }
            }
            return false;
        }

        // Every cell of the grid, ordered by ascending key( row, index ) (stable).
        template <typename Key>
        std::vector<Cell> orderedCells( const Grid& g, Key key )
        {
            std::vector<Cell> cells;
            for ( std::size_t r = 0; r < g.size(); ++r )
                for ( std::size_t i = 0; i < g[ r ].size(); ++i )
                    cells.push_back( { static_cast<uint32_t>( r ), static_cast<uint32_t>( i ) } );
            std::stable_sort( cells.begin(), cells.end(), [ & ]( const Cell& a, const Cell& b ) {
                return key( a ) < key( b );
            } );
            return cells;
        }

        // Rewrites eligible cells (in order, together with their mirror when the far bound allows
        // it) until `need` cells changed. Never changes more than `slack` cells (need <= slack).
        template <typename Eligible, typename NewCode>
        uint32_t convertCells( Grid& g, const std::vector<Cell>& order, Eligible eligible, NewCode newCode, uint32_t need,
                               uint32_t slack )
        {
            uint32_t done = 0u;
            for ( const Cell& c : order )
            {
                if ( done >= need || done >= slack )
                    break;
                if ( c.r >= g.size() || c.i >= g[ c.r ].size() || !eligible( c, g[ c.r ][ c.i ] ) )
                    continue;
                g[ c.r ][ c.i ] = newCode( c );
                ++done;

                const Cell m { c.r, static_cast<uint32_t>( mirrorIndex( g[ c.r ], c.i ) ) };
                if ( m.i != c.i && done < slack && eligible( m, g[ m.r ][ m.i ] ) )
                {
                    g[ m.r ][ m.i ] = newCode( m );
                    ++done;
                }
            }
            return done;
        }

        inline bool isFiller( int code ) noexcept
        {
            return code == kCodeAqua || code == kCodeGreen || code == kCodeOrange;
        }

        inline bool isFillerOrArmor( int code ) noexcept
        {
            return isFiller( code ) || code == kCodeBlue || code == kCodePurple;
        }

        // ---- Synthesis ------------------------------------------------------------------------
        enum class Layer : uint8_t
        {
            Empty,
            Shell,    // armor candidate
            Core,     // RED / YELLOW reactor candidate
            Fill,     // standard filler (density driven)
            Lane,     // PURPLE speed lane candidate
            Corridor, // ceiling breach channel: empty or 1-HP only
        };

        inline constexpr uint32_t kHalfSpan = 7u; // edge distances 0..6

        using LayerRow = std::array<Layer, kHalfSpan>;
        using CodeRow = std::array<int, kHalfSpan>;

        inline Layer citadelLayer( uint32_t r, uint32_t rows, uint32_t u, double rf ) noexcept
        {
            if ( u == 0u )
                return ( r == rows / 2u ) ? Layer::Empty : Layer::Shell; // flank doors
            if ( r + 1u == rows )
                return Layer::Shell;
            if ( r == 0u )
                return ( u == 2u || u == 3u ) ? Layer::Empty : Layer::Shell; // bottom gates
            if ( u >= 4u && rf >= 0.24 && rf <= 0.76 )
                return Layer::Core;
            if ( r + 2u == rows )
                return Layer::Lane;
            return Layer::Fill;
        }

        inline Layer twinGatesLayer( uint32_t r, uint32_t u, double rf ) noexcept
        {
            if ( u == 1u )
                return Layer::Shell;
            if ( u == 2u )
                return ( r % 2u == 0u ) ? Layer::Shell : Layer::Fill;
            if ( u == 0u )
                return ( rf >= 0.5 ) ? Layer::Lane : Layer::Empty;
            if ( u == 6u )
                return Layer::Lane;
            if ( u == 5u && rf >= 0.3 && rf <= 0.7 )
                return Layer::Core;
            return Layer::Fill;
        }

        inline Layer reactorLayer( uint32_t r, uint32_t rows, uint32_t u, double rf ) noexcept
        {
            const double dCore = std::fabs( rf - 0.5 );
            if ( u >= 4u && dCore <= 0.26 )
                return Layer::Core;
            if ( u >= 3u && dCore <= 0.42 )
                return Layer::Shell;
            if ( u <= 1u && ( r == 0u || r + 1u == rows ) )
                return Layer::Empty; // corner vents
            if ( rf >= 0.75 )
                return Layer::Lane;
            return Layer::Fill;
        }

        inline Layer chevronLayer( uint32_t r, uint32_t u, double rf, bool inverted, double density ) noexcept
        {
            const uint32_t q = 2u * r + ( inverted ? u : ( kHalfSpan - 1u - u ) );
            switch ( ( q / 2u ) % 4u )
            {
                case 0u:
                    return Layer::Shell;
                case 1u:
                    return Layer::Fill;
                case 2u:
                    return ( rf > 0.5 ) ? Layer::Lane : Layer::Core;
                default:
                    break;
            }
            return ( density > 0.7 ) ? Layer::Fill : Layer::Empty;
        }

        inline int pickFiller( SplitMix64& rng ) noexcept
        {
            switch ( rng.below( 3u ) )
            {
                case 0u:
                    return kCodeAqua;
                case 1u:
                    return kCodeGreen;
                default:
                    break;
            }
            return kCodeOrange;
        }

        inline int assignRole( Layer layer, bool lowerHalf, const BioCurator::LevelGenome& g, SplitMix64& rng ) noexcept
        {
            const double density = g.density;
            const double armor = g.armorRatio;
            const double red = g.redClusterRatio;
            const double purple = g.purpleRatio;
            const double yellow = g.yellowRatio;
            switch ( layer )
            {
                case Layer::Empty:
                    return kCodeNone;
                case Layer::Shell:
                    if ( rng.uniform() < 0.15 + 0.80 * armor )
                        return kCodeBlue;
                    return ( rng.uniform() < 0.5 ) ? kCodeOrange : kCodeGreen;
                case Layer::Core:
                    if ( rng.uniform() < 0.05 + 0.40 * red )
                        return kCodeRed;
                    if ( lowerHalf && rng.uniform() < 0.25 + 0.60 * yellow )
                        return kCodeYellow;
                    return ( rng.uniform() < 0.5 ) ? kCodeOrange : kCodeAqua;
                case Layer::Fill:
                    if ( rng.uniform() >= 0.30 + 0.65 * density )
                        return kCodeNone;
                    if ( lowerHalf && rng.uniform() < 0.22 * yellow )
                        return kCodeYellow;
                    if ( rng.uniform() < 0.25 * armor )
                        return kCodeBlue;
                    return pickFiller( rng );
                case Layer::Lane:
                    if ( rng.uniform() < 0.15 + 0.70 * purple )
                        return kCodePurple;
                    return ( rng.uniform() < 0.20 + 0.60 * density ) ? kCodeAqua : kCodeNone;
                case Layer::Corridor:
                    return ( rng.uniform() < 0.70 ) ? kCodeNone : kCodeGreen;
            }
            return kCodeNone;
        }

        inline Layer layerFor( Archetype a, uint32_t r, uint32_t rows, uint32_t u, bool inverted,
                               const BioCurator::LevelGenome& g ) noexcept
        {
            const double rf = ( rows > 1u ) ? static_cast<double>( r ) / static_cast<double>( rows - 1u ) : 0.0;
            switch ( a )
            {
                case Archetype::Citadel:
                    return citadelLayer( r, rows, u, rf );
                case Archetype::TwinGates:
                    return twinGatesLayer( r, u, rf );
                case Archetype::ReactorCore:
                    return reactorLayer( r, rows, u, rf );
                case Archetype::ChevronCascade:
                case Archetype::Count:
                    break;
            }
            return chevronLayer( r, u, rf, inverted, g.density );
        }

        // Builds the symmetric raw grid (before repair).
        inline Grid synthesize( Archetype archetype, uint32_t rows, const BioCurator::LevelGenome& g, SplitMix64& rng )
        {
            const bool inverted = ( rng.next() & 1u ) != 0u;
            const bool stagger = ( archetype == Archetype::ChevronCascade ) && rng.below( 4u ) != 0u;

            std::vector<LayerRow> layers( rows );
            for ( uint32_t r = 0; r < rows; ++r )
                for ( uint32_t u = 0; u < kHalfSpan; ++u )
                    layers[ r ][ u ] = layerFor( archetype, r, rows, u, inverted, g );

            // Ceiling breach channels: count and width scale with tunnelOpenness.
            const double tunnel = g.tunnelOpenness;
            const uint32_t channels = ( tunnel < 0.25 ) ? 0u : ( ( tunnel < 0.6 ) ? 1u : 2u );
            std::array<uint8_t, kHalfSpan> channelU {};
            for ( uint32_t k = 0; k < channels; ++k )
            {
                const uint32_t u = 1u + rng.below( kHalfSpan - 1u );
                channelU[ u ] = 1u;
                if ( tunnel > 0.85 && u + 1u < kHalfSpan )
                    channelU[ u + 1u ] = 1u;
            }
            for ( uint32_t r = 0; r < rows; ++r )
                for ( uint32_t u = 0; u < kHalfSpan; ++u )
                    if ( channelU[ u ] != 0u )
                        layers[ r ][ u ] = Layer::Corridor;

            std::vector<CodeRow> codes( rows );
            for ( uint32_t r = 0; r < rows; ++r )
            {
                const bool lowerHalf = r <= rows / 2u;
                for ( uint32_t u = 0; u < kHalfSpan; ++u )
                    codes[ r ][ u ] = assignRole( layers[ r ][ u ], lowerHalf, g, rng );
            }

            // Compact RED chain-blast clusters (2..3 bricks, mirrored).
            const uint32_t clusters = 1u + ( g.redClusterRatio > 0.55f ? 1u : 0u );
            for ( uint32_t k = 0; k < clusters; ++k )
            {
                const uint32_t r = 1u + rng.below( rows - 2u );
                const uint32_t u0 = 1u + rng.below( kHalfSpan - 2u );
                const uint32_t len = 2u + ( rng.uniform() < g.redClusterRatio ? 1u : 0u );
                for ( uint32_t u = u0; u < ( std::min )( kHalfSpan, u0 + len ); ++u )
                    codes[ r ][ u ] = kCodeRed;
            }

            Grid grid( rows );
            for ( uint32_t r = 0; r < rows; ++r )
            {
                std::vector<int>& row = grid[ r ];
                if ( stagger && ( r % 2u ) == 1u )
                {
                    row.assign( kStaggeredFullCols + 1u, kCodeNone );
                    row[ 0 ] = kCodeHalf;
                }
                else
                {
                    row.assign( kMaxCols, kCodeNone );
                }
                for ( std::size_t i = 0; i < row.size(); ++i )
                {
                    if ( row[ i ] == kCodeHalf )
                        continue;
                    row[ i ] = codes[ r ][ edgeDistance( row, i ) ];
                }
            }
            return grid;
        }

        // ---- Repair ---------------------------------------------------------------------------
        // Mirror-symmetric AQUA / GREEN filler pattern (by row and distance from the side wall).
        inline auto symmetricFiller( const Grid& g ) noexcept
        {
            return [ &g ]( const Cell& c ) {
                return ( ( c.r + edgeDistance( g[ c.r ], c.i ) ) % 2u == 0u ) ? kCodeAqua : kCodeGreen;
            };
        }

        inline void repairGeometry( Grid& g )
        {
            if ( g.size() > kMaxRows )
                g.resize( kMaxRows );
            while ( g.size() < kMinRows )
                g.emplace_back( kMaxCols, kCodeNone );
            for ( auto& row : g )
            {
                for ( int& code : row )
                    if ( code < kCodeNone || code > kCodeHalf )
                        code = kCodeNone;
                while ( !row.empty() && rowWidthPx( row ) > kArenaWidthPx + 1e-3f )
                    row.pop_back();
            }
        }

        inline void repairLiveCount( Grid& g, uint32_t maxLive )
        {
            const uint32_t rows = static_cast<uint32_t>( g.size() );
            uint32_t live = countLive( g );
            if ( live < kMinLiveBricks )
            {
                // Fill empty cells from the middle rows outward, centre columns first.
                const auto order = orderedCells( g, [ & ]( const Cell& c ) {
                    const int dr = std::abs( static_cast<int>( 2u * c.r ) - static_cast<int>( rows - 1u ) );
                    return dr * 16 - static_cast<int>( edgeDistance( g[ c.r ], c.i ) );
                } );
                convertCells( g, order, []( const Cell&, int code ) { return code == kCodeNone; }, symmetricFiller( g ),
                              kMinLiveBricks - live, maxLive - live );
                return;
            }
            if ( live <= maxLive )
                return;

            // Clear from the top rows down, centre first: filler, then armor / lanes, then roles.
            const auto order = orderedCells( g, [ & ]( const Cell& c ) {
                return -static_cast<int>( c.r ) * 16 - static_cast<int>( edgeDistance( g[ c.r ], c.i ) );
            } );
            const auto clearTo = []( const Cell& ) { return kCodeNone; };
            const auto passes = std::array<int, 4> { 0, 1, 2, 3 };
            for ( const int pass : passes )
            {
                live = countLive( g );
                if ( live <= maxLive )
                    return;
                const auto eligible = [ pass ]( const Cell&, int code ) {
                    switch ( pass )
                    {
                        case 0:
                            return isFiller( code );
                        case 1:
                            return code == kCodeBlue || code == kCodePurple;
                        case 2:
                            return code == kCodeYellow;
                        default:
                            break;
                    }
                    return isLiveBrick( code );
                };
                convertCells( g, order, eligible, clearTo, live - maxLive, live - kMinLiveBricks );
            }
        }

        // ---- Calibration level (Stage 1 Level 1) ---------------------------------------------------
        inline bool liveAt( const Grid& g, std::size_t r, std::ptrdiff_t i ) noexcept
        {
            return r < g.size() && i >= 0 && static_cast<std::size_t>( i ) < g[ r ].size() &&
                   isLiveBrick( g[ r ][ static_cast<std::size_t>( i ) ] );
        }

        // Live orthogonal neighbours of cell (r, i): left / right in its row, same index above / below.
        inline uint32_t liveNeighbours( const Grid& g, std::size_t r, std::size_t i ) noexcept
        {
            const auto ii = static_cast<std::ptrdiff_t>( i );
            uint32_t n = ( liveAt( g, r, ii - 1 ) ? 1u : 0u ) + ( liveAt( g, r, ii + 1 ) ? 1u : 0u );
            if ( r > 0u )
                n += liveAt( g, r - 1u, ii ) ? 1u : 0u;
            n += liveAt( g, r + 1u, ii ) ? 1u : 0u;
            return n;
        }

        inline uint32_t rowLiveCount( const std::vector<int>& row ) noexcept
        {
            uint32_t n = 0u;
            for ( const int code : row )
                n += isLiveBrick( code ) ? 1u : 0u;
            return n;
        }

        // An empty bottom or top row gets a centred, mirrored filler pair so the calibration fortress
        // always spans its full height.
        inline void seedEdgeRows( Grid& g )
        {
            if ( g.empty() )
                return;
            const std::array<std::size_t, 2> edges { 0u, g.size() - 1u };
            for ( const std::size_t r : edges )
            {
                std::vector<int>& row = g[ r ];
                if ( row.empty() || rowLiveCount( row ) > 0u )
                    continue;
                const std::size_t i = row.size() / 2u;
                const std::size_t m = mirrorIndex( row, i );
                const int code = ( ( r + edgeDistance( row, i ) ) % 2u == 0u ) ? kCodeAqua : kCodeGreen;
                row[ i ] = code;
                row[ m ] = code;
            }
        }

        // Trims the calibration level to `target` live bricks (one off at most, always within
        // [kMinLiveBricks, kCalibrationMaxLive]), one mirrored pair at a time: the densest row first, never a row's last
        // pair, never stranding a neighbour without any live neighbour, loose cells before cluster
        // cores. Filler (and RED above its 25% share) goes first, then armor / lanes, then spare
        // RED / YELLOW above their minimums, then anything.
        inline void trimCalibration( Grid& g, uint32_t target )
        {
            constexpr uint32_t kMinRowLive = 2u;
            // A mirrored pair may land one brick off target: above it, unless that would pass the
            // calibration ceiling.
            const uint32_t lowest = ( std::max )( kMinLiveBricks, ( target >= kCalibrationMaxLive ) ? target - 1u : target );
            const std::array<int, 4> passes { 0, 1, 2, 3 };
            for ( const int pass : passes )
            {
                for ( ;; )
                {
                    const uint32_t live = countLive( g );
                    if ( live <= target )
                        return;
                    const uint32_t red = countCode( g, kCodeRed );
                    const uint32_t yellow = countCode( g, kCodeYellow );
                    const bool redExcess = red * 100u > live * kCalibrationRedSharePercent;

                    bool found = false;
                    Cell best {};
                    std::array<int, 6> bestKey {};
                    for ( std::size_t r = 0; r < g.size(); ++r )
                    {
                        const uint32_t rowLive = rowLiveCount( g[ r ] );
                        for ( std::size_t i = 0; i < g[ r ].size(); ++i )
                        {
                            const int code = g[ r ][ i ];
                            if ( !isLiveBrick( code ) )
                                continue;
                            const std::size_t m = mirrorIndex( g[ r ], i );
                            if ( m < i )
                                continue; // each mirrored pair once
                            const uint32_t k = ( m != i && isLiveBrick( g[ r ][ m ] ) ) ? 2u : 1u;

                            bool eligible = false;
                            switch ( pass )
                            {
                                case 0:
                                    eligible = isFiller( code ) || ( code == kCodeRed && redExcess && red >= kMinRed + k );
                                    break;
                                case 1:
                                    eligible = isFillerOrArmor( code ) || ( code == kCodeRed && redExcess && red >= kMinRed + k );
                                    break;
                                case 2:
                                    eligible = isFillerOrArmor( code ) || ( code == kCodeRed && red >= kMinRed + k ) ||
                                               ( code == kCodeYellow && yellow >= kMinYellow + k );
                                    break;
                                default:
                                    eligible = true;
                                    break;
                            }
                            if ( !eligible || rowLive < kMinRowLive + k || live < lowest + k )
                                continue;

                            // Would the removal strand a neighbour (no live neighbour left)?
                            const int saved = g[ r ][ i ];
                            const int savedM = g[ r ][ m ];
                            g[ r ][ i ] = kCodeNone;
                            g[ r ][ m ] = kCodeNone;
                            bool strands = false;
                            for ( std::size_t rr = ( r == 0u ? 0u : r - 1u ); rr <= ( std::min )( g.size() - 1u, r + 1u ); ++rr )
                            {
                                for ( std::size_t j = 0; j < g[ rr ].size() && !strands; ++j )
                                {
                                    const bool adjacent = ( j + 1u >= i && j <= i + 1u ) || ( j + 1u >= m && j <= m + 1u );
                                    strands = adjacent && isLiveBrick( g[ rr ][ j ] ) && liveNeighbours( g, rr, j ) == 0u;
                                }
                            }
                            g[ r ][ i ] = saved;
                            g[ r ][ m ] = savedM;

                            const uint32_t own = liveNeighbours( g, r, i );
                            const std::array<int, 6> key {
                                strands ? 1 : 0,
                                ( own == 0u ) ? 0 : 1,
                                -static_cast<int>( rowLive ),
                                static_cast<int>( own ),
                                -static_cast<int>( r ),
                                static_cast<int>( edgeDistance( g[ r ], i ) ),
                            };
                            if ( !found || key < bestKey )
                            {
                                found = true;
                                bestKey = key;
                                best = { static_cast<uint32_t>( r ), static_cast<uint32_t>( i ) };
                            }
                        }
                    }
                    if ( !found )
                        break;
                    std::vector<int>& row = g[ best.r ];
                    const std::size_t m = mirrorIndex( row, best.i );
                    row[ best.i ] = kCodeNone;
                    row[ m ] = kCodeNone;
                }
            }
        }

        // maxRed (kMinRed..kMaxRed) lowers the RED ceiling (the calibration level keeps RED <= 25%).
        inline void repairRed( Grid& g, uint32_t maxRed = kMaxRed )
        {
            maxRed = std::clamp( maxRed, kMinRed, kMaxRed );
            const uint32_t rows = static_cast<uint32_t>( g.size() );
            const uint32_t red = countCode( g, kCodeRed );
            if ( red < kMinRed )
            {
                // Middle rows, centre first: mirrored centre cells form adjacent pairs.
                const auto order = orderedCells( g, [ & ]( const Cell& c ) {
                    const int dr = std::abs( static_cast<int>( 2u * c.r ) - static_cast<int>( rows - 1u ) );
                    return dr * 16 - static_cast<int>( edgeDistance( g[ c.r ], c.i ) );
                } );
                const auto toRed = []( const Cell& ) { return kCodeRed; };
                const auto passes = std::array<int, 3> { 0, 1, 2 };
                for ( const int pass : passes )
                {
                    const uint32_t now = countCode( g, kCodeRed );
                    if ( now >= kMinRed )
                        return;
                    const auto eligible = [ pass ]( const Cell&, int code ) {
                        if ( pass == 0 )
                            return isFiller( code );
                        if ( pass == 1 )
                            return code == kCodeBlue || code == kCodePurple;
                        return code == kCodeYellow;
                    };
                    convertCells( g, order, eligible, toRed, kMinRed - now, maxRed - now );
                }
                return;
            }
            if ( red <= maxRed )
                return;
            const auto order = orderedCells( g, [ & ]( const Cell& c ) {
                return -static_cast<int>( c.r ) * 16 + static_cast<int>( edgeDistance( g[ c.r ], c.i ) );
            } );
            convertCells( g, order, []( const Cell&, int code ) { return code == kCodeRed; }, symmetricFiller( g ), red - maxRed,
                          red - kMinRed );
        }

        inline void repairYellow( Grid& g, uint32_t maxLive )
        {
            const uint32_t rows = static_cast<uint32_t>( g.size() );
            const uint32_t half = rows / 2u;

            // YELLOW economy lives in the lower half (capsules fall toward the paddle).
            for ( uint32_t r = half + 1u; r < rows; ++r )
                for ( int& code : g[ r ] )
                    if ( code == kCodeYellow )
                        code = kCodeAqua;

            const uint32_t yellow = countCode( g, kCodeYellow );
            if ( yellow > kMaxYellow )
            {
                const auto order = orderedCells( g, [ & ]( const Cell& c ) {
                    return -static_cast<int>( c.r ) * 16 + static_cast<int>( edgeDistance( g[ c.r ], c.i ) );
                } );
                convertCells( g, order, []( const Cell&, int code ) { return code == kCodeYellow; },
                              []( const Cell& ) { return kCodeAqua; }, yellow - kMaxYellow, yellow - kMinYellow );
                return;
            }
            if ( yellow >= kMinYellow )
                return;

            // Lower half, bottom row first, centre first.
            const auto lowerOrder = orderedCells( g, [ & ]( const Cell& c ) {
                return static_cast<int>( c.r ) * 16 - static_cast<int>( edgeDistance( g[ c.r ], c.i ) );
            } );
            const auto toYellow = []( const Cell& ) { return kCodeYellow; };
            convertCells( g, lowerOrder,
                          [ half ]( const Cell& c, int code ) { return c.r <= half && isFillerOrArmor( code ); }, toYellow,
                          kMinYellow - yellow, kMaxYellow - yellow );

            // Not enough bricks to convert: place YELLOW into empty lower cells (mirrored pairs),
            // keeping the live cap by clearing mirrored filler pairs, upper half first.
            const auto clearOrder = orderedCells( g, [ & ]( const Cell& c ) {
                return -static_cast<int>( c.r ) * 16 - static_cast<int>( edgeDistance( g[ c.r ], c.i ) );
            } );
            const auto clearPair = [ & ]( bool upperOnly ) {
                for ( const Cell& k : clearOrder )
                {
                    if ( ( upperOnly && k.r <= half ) || !isFillerOrArmor( g[ k.r ][ k.i ] ) )
                        continue;
                    const std::size_t m = mirrorIndex( g[ k.r ], k.i );
                    g[ k.r ][ k.i ] = kCodeNone;
                    if ( m != k.i && isFillerOrArmor( g[ k.r ][ m ] ) )
                        g[ k.r ][ m ] = kCodeNone;
                    return true;
                }
                return false;
            };
            for ( const Cell& c : lowerOrder )
            {
                const uint32_t now = countCode( g, kCodeYellow );
                if ( now >= kMinYellow )
                    break;
                if ( c.r > half || g[ c.r ][ c.i ] != kCodeNone )
                    continue;
                g[ c.r ][ c.i ] = kCodeYellow;
                const std::size_t m = mirrorIndex( g[ c.r ], c.i );
                if ( m != c.i && g[ c.r ][ m ] == kCodeNone && now + 2u <= kMaxYellow )
                    g[ c.r ][ m ] = kCodeYellow;
                while ( countLive( g ) > maxLive )
                {
                    if ( !clearPair( true ) && !clearPair( false ) )
                        break;
                }
            }
        }

        inline void repairPurple( Grid& g )
        {
            const uint32_t live = countLive( g );
            const uint32_t cap = ( std::max )( 1u, live * kPurpleSharePercent / 100u );
            const uint32_t purple = countCode( g, kCodePurple );
            if ( purple > cap )
            {
                // Keep the upper speed lanes: remove PURPLE from the bottom rows first.
                const auto order = orderedCells( g, [ & ]( const Cell& c ) {
                    return static_cast<int>( c.r ) * 16 + static_cast<int>( edgeDistance( g[ c.r ], c.i ) );
                } );
                convertCells( g, order, []( const Cell&, int code ) { return code == kCodePurple; }, symmetricFiller( g ), purple - cap,
                              purple );
            }

            for ( std::size_t r = 0; r < g.size(); ++r )
            {
                uint32_t liveInRow = 0u;
                uint32_t purpleInRow = 0u;
                for ( const int code : g[ r ] )
                {
                    liveInRow += isLiveBrick( code ) ? 1u : 0u;
                    purpleInRow += ( code == kCodePurple ) ? 1u : 0u;
                }
                if ( liveInRow == 0u )
                    continue;
                if ( purpleInRow * 2u > liveInRow )
                {
                    std::vector<Cell> order;
                    order.reserve( g[ r ].size() );
                    for ( std::size_t i = 0; i < g[ r ].size(); ++i )
                        order.push_back( { static_cast<uint32_t>( r ), static_cast<uint32_t>( i ) } );
                    convertCells( g, order, []( const Cell&, int code ) { return code == kCodePurple; }, symmetricFiller( g ),
                                  purpleInRow - liveInRow / 2u, purpleInRow );
                }
                break; // only the bottom live row
            }
        }

        // Converts the HP > 1 bricks of aligned column `col` (the nearest cell of each row, the left
        // one on a staggered tie) and of their mirror cells into AQUA.
        inline void carveColumnPair( Grid& g, uint32_t col, unsigned short stage ) noexcept
        {
            const float centerX = kBrickWidthPx * static_cast<float>( col ) + kHalfWidthPx;
            for ( auto& row : g )
            {
                float x = 0.0f;
                float bestDist = kArenaWidthPx;
                std::size_t best = row.size();
                for ( std::size_t i = 0; i < row.size(); ++i )
                {
                    const float w = cellWidthPx( row[ i ] );
                    const float d = std::fabs( x + 0.5f * w - centerX );
                    if ( d < bestDist )
                    {
                        bestDist = d;
                        best = i;
                    }
                    x += w;
                }
                if ( best >= row.size() )
                    continue;
                const std::array<std::size_t, 2> pair { best, mirrorIndex( row, best ) };
                for ( const std::size_t i : pair )
                {
                    if ( isLiveBrick( row[ i ] ) && hpOf( row[ i ], stage ) > 1u )
                        row[ i ] = kCodeAqua;
                }
            }
        }

        inline void repairChannel( Grid& g, unsigned short stage )
        {
            if ( hasCeilingChannel( g, stage ) )
                return;
            const std::array<uint32_t, 7> columns { 6u, 2u, 4u, 0u, 5u, 3u, 1u };
            for ( const uint32_t c : columns )
            {
                carveColumnPair( g, c, stage );
                if ( hasCeilingChannel( g, stage ) )
                    return;
            }
        }

        inline void repairEhp( Grid& g, unsigned short stage, uint32_t maxEhp )
        {
            uint32_t total = totalEhpOf( g, stage );
            if ( total <= maxEhp )
                return;
            // Inner cells first (keeps the outer armor silhouette), top rows first.
            const auto order = orderedCells( g, [ & ]( const Cell& c ) {
                return -static_cast<int>( edgeDistance( g[ c.r ], c.i ) ) * 16 - static_cast<int>( c.r );
            } );
            const std::array<int, 3> downgrade { kCodeBlue, kCodePurple, kCodeOrange };
            for ( const int code : downgrade )
            {
                if ( hpOf( code, stage ) <= 1u )
                    continue;
                for ( const Cell& c : order )
                {
                    if ( total <= maxEhp )
                        return;
                    if ( g[ c.r ][ c.i ] != code )
                        continue;
                    const std::size_t m = mirrorIndex( g[ c.r ], c.i );
                    total -= hpOf( code, stage ) - 1u;
                    g[ c.r ][ c.i ] = kCodeAqua;
                    if ( m != c.i && g[ c.r ][ m ] == code )
                    {
                        total -= hpOf( code, stage ) - 1u;
                        g[ c.r ][ m ] = kCodeAqua;
                    }
                }
            }
        }
    } // namespace detail

    // Calibration live-brick target: 24 (sparse genome) .. 28 (dense genome).
    inline uint32_t calibrationLiveTarget( const BioCurator::LevelGenome& genome ) noexcept
    {
        const float density = detail::sanitizeAxis( genome.density );
        const auto extra = static_cast<uint32_t>( std::lround( static_cast<double>( density ) *
                                                               static_cast<double>( kCalibrationMaxLive - kCalibrationMinLive ) ) );
        return ( std::min )( kCalibrationMinLive + extra, kCalibrationMaxLive );
    }

    // Calibration armor headroom: extra BLUE hit points above one per brick, 0 (no armor) .. 5.
    inline constexpr uint32_t kCalibrationMaxArmorHp = 5u;

    inline uint32_t calibrationArmorAllowance( const BioCurator::LevelGenome& genome ) noexcept
    {
        const float armor = detail::sanitizeAxis( genome.armorRatio );
        return static_cast<uint32_t>( std::lround( static_cast<double>( armor ) * static_cast<double>( kCalibrationMaxArmorHp ) ) );
    }

    // Pure validator checking every playability invariant (including per-level maxEhpFor).
    // Not noexcept: the channel search allocates (std::bad_alloc propagates to the caller).
    inline ValidationResult validate( const Grid& grid, unsigned short level, unsigned short stage )
    {
        ValidationResult v {};
        v.maxEhp = maxEhpFor( level, stage );

        bool codesOk = true;
        v.rowWidthsOk = true;
        uint32_t yellowUpper = 0u;
        const std::size_t half = grid.size() / 2u;
        for ( std::size_t r = 0; r < grid.size(); ++r )
        {
            if ( detail::rowWidthPx( grid[ r ] ) > kArenaWidthPx + 1e-3f )
                v.rowWidthsOk = false;
            for ( const int code : grid[ r ] )
            {
                if ( code < kCodeNone || code > kCodeHalf )
                {
                    codesOk = false;
                    continue;
                }
                if ( !isLiveBrick( code ) )
                    continue;
                ++v.liveBricks;
                v.totalEhp += detail::hpOf( code, stage );
                v.redCount += ( code == kCodeRed ) ? 1u : 0u;
                v.yellowCount += ( code == kCodeYellow ) ? 1u : 0u;
                v.purpleCount += ( code == kCodePurple ) ? 1u : 0u;
                v.blueCount += ( code == kCodeBlue ) ? 1u : 0u;
                yellowUpper += ( code == kCodeYellow && r > half ) ? 1u : 0u;
            }
        }

        v.purpleBottomSafe = true;
        for ( const auto& row : grid )
        {
            uint32_t liveInRow = 0u;
            uint32_t purpleInRow = 0u;
            for ( const int code : row )
            {
                liveInRow += isLiveBrick( code ) ? 1u : 0u;
                purpleInRow += ( code == kCodePurple ) ? 1u : 0u;
            }
            if ( liveInRow == 0u )
                continue;
            v.purpleBottomSafe = purpleInRow * 2u <= liveInRow;
            break;
        }

        v.hasCeilingChannel = codesOk && detail::hasCeilingChannel( grid, stage );

        const bool rowsOk = grid.size() >= kMinRows && grid.size() <= kMaxRows;
        const bool liveOk = v.liveBricks >= kMinLiveBricks && v.liveBricks <= maxLiveFor( level, stage );
        const bool ehpOk = v.totalEhp <= v.maxEhp;
        const bool redOk = v.redCount >= kMinRed && v.redCount <= kMaxRed;
        const bool yellowOk = v.yellowCount >= kMinYellow && v.yellowCount <= kMaxYellow && yellowUpper == 0u;
        const uint32_t purpleCap = ( std::max )( 1u, v.liveBricks * kPurpleSharePercent / 100u );
        const bool purpleOk = v.purpleCount <= purpleCap && v.purpleBottomSafe;
        v.valid = rowsOk && codesOk && v.rowWidthsOk && liveOk && ehpOk && redOk && yellowOk && purpleOk &&
                  v.hasCeilingChannel;
        return v;
    }

    // Deterministic SplitMix64 generator + mandatory invariant repair pass.
    // level is 1-based (clamped to 1..5), stage is 0-based (0 = Stage 1, 1 = Stage 2, ...).
    inline LevelSpec generate( unsigned short level, unsigned short stage, const BioCurator::LevelGenome& genome,
                               uint64_t seed = 0x5758464F52545245ull )
    {
        const uint32_t safeLevel = std::clamp<uint32_t>( static_cast<uint32_t>( level ), 1u, 5u );
        const unsigned short safeLevelShort = static_cast<unsigned short>( safeLevel );
        const BioCurator::LevelGenome g = detail::sanitizeGenome( genome );

        detail::SplitMix64 rng( seed ^ ( static_cast<uint64_t>( stage ) * 0x9E3779B97F4A7C15ULL ) ^
                                ( static_cast<uint64_t>( safeLevel ) * 0xBF58476D1CE4E5B9ULL ) ^ genome.neuralSignature );

        const bool calibration = isCalibrationLevel( safeLevelShort, stage );
        const uint32_t rows = calibration
            ? kMinRows
            : std::clamp<uint32_t>( 5u + ( safeLevel - 1u ) + ( g.density > 0.65f ? 1u : 0u ), kMinRows, kMaxRows );

        // Silhouette: level, stage and the quantized archetype bias, so consecutive levels of one
        // stage never repeat the same layout.
        const uint32_t biasQ = ( std::min )( 3u, static_cast<uint32_t>( g.archetypeBias * 4.0f ) );
        const uint32_t archetypeCount = static_cast<uint32_t>( Archetype::Count );
        const auto archetype =
            static_cast<Archetype>( ( ( safeLevel - 1u ) + static_cast<uint32_t>( stage ) + biasQ ) % archetypeCount );

        Grid grid = detail::synthesize( archetype, rows, g, rng );

        uint32_t maxEhp = generationMaxEhp( safeLevelShort, stage );
        uint32_t maxLive = generationMaxLive( safeLevelShort, stage );
        detail::repairGeometry( grid );
        if ( calibration )
        {
            detail::seedEdgeRows( grid );
            if ( detail::countLive( grid ) < kMinLiveBricks )
                detail::repairLiveCount( grid, maxLive ); // fill a sparse raw grid up to kMinLiveBricks
            detail::trimCalibration( grid, calibrationLiveTarget( g ) );
            maxLive = ( std::max )( kMinLiveBricks, detail::countLive( grid ) );
            detail::repairRed( grid, ( std::max )( kMinRed, maxLive * kCalibrationRedSharePercent / 100u ) );
            // Armor headroom follows the genome: 0..5 extra BLUE hit points (never above 32 EHP).
            maxEhp = ( std::min )( maxEhp, detail::countLive( grid ) + calibrationArmorAllowance( g ) );
        }
        else
        {
            detail::repairLiveCount( grid, maxLive );
            detail::repairRed( grid );
        }
        detail::repairYellow( grid, maxLive );
        detail::repairPurple( grid );
        detail::repairChannel( grid, stage );
        detail::repairEhp( grid, stage, maxEhp );

        LevelSpec spec {};
        const ValidationResult v = validate( grid, safeLevelShort, stage );
        spec.grid = std::move( grid );
        spec.archetype = archetype;
        spec.liveBricks = v.liveBricks;
        spec.totalEhp = v.totalEhp;
        spec.redCount = v.redCount;
        spec.yellowCount = v.yellowCount;
        spec.purpleCount = v.purpleCount;
        spec.blueCount = v.blueCount;
        spec.hasCeilingChannel = v.hasCeilingChannel;
        return spec;
    }
} // namespace LevelArchitect
