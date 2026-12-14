#include <algorithm>
#include <cstdint>
#include <limits>
#include <set>
#include <string>
#include <vector>
#include <gtest/gtest.h>

#include "BioCuratorBridge.hpp"
#include "BrickMechanics.hpp"
#include "LevelArchitect.hpp"

namespace
{
    using LevelArchitect::Grid;

    BioCurator::LevelGenome makeGenome( float density, float armor, float red, float purple, float yellow, float tunnel,
                                        float bias, uint64_t signature = 0u )
    {
        BioCurator::LevelGenome g {};
        g.density = density;
        g.armorRatio = armor;
        g.redClusterRatio = red;
        g.purpleRatio = purple;
        g.yellowRatio = yellow;
        g.tunnelOpenness = tunnel;
        g.archetypeBias = bias;
        g.neuralSignature = signature;
        return g;
    }

    std::vector<BioCurator::LevelGenome> cornerGenomes()
    {
        std::vector<BioCurator::LevelGenome> out;
        out.push_back( BioCurator::LevelGenome {} );
        out.push_back( makeGenome( 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f ) );
        out.push_back( makeGenome( 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f ) );
        out.push_back( makeGenome( 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f ) );
        out.push_back( makeGenome( 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f ) );
        out.push_back( makeGenome( 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.5f, 0.6f ) );
        out.push_back( makeGenome( 0.2f, 0.9f, 0.3f, 0.9f, 0.4f, 0.9f, 0.3f ) );
        return out;
    }

    float rowWidthPx( const std::vector<int>& row )
    {
        float w = 0.0f;
        for ( const int code : row )
            w += ( code == BrickMechanics::kTypeHalf ) ? LevelArchitect::kHalfWidthPx : LevelArchitect::kBrickWidthPx;
        return w;
    }

    uint32_t recomputeEhp( const Grid& grid, unsigned short stage )
    {
        uint32_t total = 0u;
        for ( const auto& row : grid )
            for ( const int code : row )
                if ( LevelArchitect::isLiveBrick( code ) )
                    total += BrickMechanics::initialHpForType( static_cast<unsigned char>( code ), stage );
        return total;
    }

    // Left-right mirror symmetry (a staggered row mirrors its full cells around the HALF lead).
    bool isMirrorSymmetric( const Grid& grid )
    {
        for ( const auto& row : grid )
        {
            const std::size_t n = row.size();
            const bool staggered = n > 0u && row.front() == BrickMechanics::kTypeHalf;
            for ( std::size_t i = 0; i < n; ++i )
            {
                const std::size_t m = staggered ? ( ( i == 0u ) ? 0u : n - i ) : n - 1u - i;
                if ( row[ i ] != row[ m ] )
                    return false;
            }
        }
        return true;
    }

    std::string dumpGrid( const Grid& grid )
    {
        std::string out;
        for ( std::size_t r = grid.size(); r-- > 0u; )
        {
            for ( const int code : grid[ r ] )
                out += static_cast<char>( '0' + code );
            out += '\n';
        }
        return out;
    }

    // A playable baseline grid (5 rows x 14 cols) that passes validate() at level 1, stage 0.
    Grid baselineGrid()
    {
        Grid g( 5, std::vector<int>( 14, 0 ) );
        for ( std::size_t i = 0; i < 14; ++i )
        {
            g[ 0 ][ i ] = ( i == 2 || i == 5 || i == 8 ) ? 3 : 1;
            g[ 2 ][ i ] = ( i >= 5 && i <= 8 ) ? 2 : 4;
            g[ 4 ][ i ] = 5;
        }
        return g;
    }
}

TEST( LevelArchitectTest, BaselineGridIsValid )
{
    const auto v = LevelArchitect::validate( baselineGrid(), 1, 0 );
    EXPECT_TRUE( v.valid );
    EXPECT_EQ( v.liveBricks, 42u );
    EXPECT_EQ( v.redCount, 4u );
    EXPECT_EQ( v.yellowCount, 3u );
    EXPECT_TRUE( v.hasCeilingChannel );
}

TEST( LevelArchitectTest, AllArchetypesAndSweepSatisfyInvariants )
{
    const auto genomes = cornerGenomes();
    std::set<int> archetypes;
    for ( uint64_t seed = 0; seed < 200u; ++seed )
    {
        for ( unsigned short level = 1; level <= 5; ++level )
        {
            for ( unsigned short stage = 0; stage <= 4; ++stage )
            {
                for ( const auto& genome : genomes )
                {
                    const auto spec = LevelArchitect::generate( level, stage, genome, seed * 0x1234567ull + 17u );
                    const auto v = LevelArchitect::validate( spec.grid, level, stage );
                    ASSERT_TRUE( v.valid ) << "seed=" << seed << " level=" << level << " stage=" << stage
                                           << " live=" << v.liveBricks << " ehp=" << v.totalEhp << "/" << v.maxEhp
                                           << " red=" << v.redCount << " yellow=" << v.yellowCount
                                           << " purple=" << v.purpleCount << " channel=" << v.hasCeilingChannel
                                           << " widths=" << v.rowWidthsOk << " bottom=" << v.purpleBottomSafe;
                    ASSERT_TRUE( isMirrorSymmetric( spec.grid ) ) << "seed=" << seed << " level=" << level
                                                                   << " stage=" << stage << "\n" << dumpGrid( spec.grid );
                    EXPECT_EQ( spec.liveBricks, v.liveBricks );
                    EXPECT_EQ( spec.totalEhp, v.totalEhp );
                    EXPECT_TRUE( spec.hasCeilingChannel );
                    EXPECT_GE( spec.grid.size(), LevelArchitect::kMinRows );
                    EXPECT_LE( spec.grid.size(), LevelArchitect::kMaxRows );
                    archetypes.insert( static_cast<int>( spec.archetype ) );
                }
            }
        }
    }
    EXPECT_EQ( archetypes.size(), static_cast<std::size_t>( LevelArchitect::Archetype::Count ) );

    // Tightest budget: Stage 1 Level 1 (maxEhp 55 < 85) with a maximal armor genome.
    const auto heavy = makeGenome( 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.5f );
    const auto spec = LevelArchitect::generate( 1, 0, heavy );
    const auto v = LevelArchitect::validate( spec.grid, 1, 0 );
    EXPECT_TRUE( v.valid );
    EXPECT_TRUE( isMirrorSymmetric( spec.grid ) );
    EXPECT_EQ( v.maxEhp, 55u );
    EXPECT_LE( v.totalEhp, 55u );
    EXPECT_LE( v.liveBricks, 55u );
}

TEST( LevelArchitectTest, DeterministicForIdenticalInputs )
{
    const auto genome = makeGenome( 0.7f, 0.4f, 0.6f, 0.3f, 0.5f, 0.45f, 0.8f, 0xDEADBEEFull );
    for ( unsigned short stage = 0; stage <= 4; ++stage )
    {
        const auto a = LevelArchitect::generate( 3, stage, genome, 42u );
        const auto b = LevelArchitect::generate( 3, stage, genome, 42u );
        EXPECT_EQ( a.grid, b.grid );
        EXPECT_EQ( a.archetype, b.archetype );
        EXPECT_EQ( a.liveBricks, b.liveBricks );
        EXPECT_EQ( a.totalEhp, b.totalEhp );
        EXPECT_EQ( a.redCount, b.redCount );
        EXPECT_EQ( a.yellowCount, b.yellowCount );
        EXPECT_EQ( a.purpleCount, b.purpleCount );
        EXPECT_EQ( a.blueCount, b.blueCount );
        EXPECT_EQ( a.hasCeilingChannel, b.hasCeilingChannel );
    }
}

TEST( LevelArchitectTest, DifferentNeuralSignaturesVaryLayout )
{
    auto genome = makeGenome( 0.6f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 1u );
    const auto base = LevelArchitect::generate( 2, 1, genome );
    std::set<Grid> layouts;
    layouts.insert( base.grid );
    for ( uint64_t sig = 2u; sig < 10u; ++sig )
    {
        genome.neuralSignature = sig * 0x9E3779B97F4A7C15ull;
        const auto spec = LevelArchitect::generate( 2, 1, genome );
        EXPECT_TRUE( LevelArchitect::validate( spec.grid, 2, 1 ).valid );
        EXPECT_TRUE( isMirrorSymmetric( spec.grid ) );
        layouts.insert( spec.grid );
    }
    EXPECT_GE( layouts.size(), 5u );

    genome.neuralSignature = 0xA5A5A5A5A5A5A5A5ull;
    EXPECT_NE( LevelArchitect::generate( 2, 1, genome ).grid, base.grid );
}

TEST( LevelArchitectTest, EscalationVsStabilizationGenomeDiverges )
{
    const auto escalate = makeGenome( 1.0f, 1.0f, 0.5f, 0.5f, 0.5f, 0.0f, 0.5f );
    const auto stabilize = makeGenome( 0.0f, 0.0f, 0.5f, 0.5f, 1.0f, 1.0f, 0.5f );
    constexpr unsigned short kStage = 2;
    double ehpHigh = 0.0;
    double ehpLow = 0.0;
    double blueHigh = 0.0;
    double blueLow = 0.0;
    int samples = 0;
    for ( unsigned short level = 1; level <= 5; ++level )
    {
        for ( uint64_t seed = 0; seed < 20u; ++seed )
        {
            const auto hi = LevelArchitect::generate( level, kStage, escalate, seed );
            const auto lo = LevelArchitect::generate( level, kStage, stabilize, seed );
            ASSERT_TRUE( LevelArchitect::validate( hi.grid, level, kStage ).valid );
            ASSERT_TRUE( LevelArchitect::validate( lo.grid, level, kStage ).valid );
            EXPECT_TRUE( isMirrorSymmetric( hi.grid ) );
            EXPECT_TRUE( isMirrorSymmetric( lo.grid ) );
            ehpHigh += hi.totalEhp;
            ehpLow += lo.totalEhp;
            blueHigh += hi.blueCount;
            blueLow += lo.blueCount;
            ++samples;
        }
    }
    ehpHigh /= samples;
    ehpLow /= samples;
    blueHigh /= samples;
    blueLow /= samples;
    EXPECT_GT( ehpHigh, ehpLow );
    EXPECT_GT( blueHigh, blueLow );
}

TEST( LevelArchitectTest, NonFiniteAndOutOfRangeGenomeClampedSafely )
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const std::vector<float> bad { nan, inf, -inf, -5.0f, 99.0f };
    for ( const float x : bad )
    {
        const auto genome = makeGenome( x, x, x, x, x, x, x, ~0ull );
        for ( unsigned short level : { 0, 1, 3, 5, 6, 65535 } )
        {
            for ( unsigned short stage : { 0, 2, 4, 9, 65535 } )
            {
                const auto spec = LevelArchitect::generate( level, stage, genome );
                const auto v = LevelArchitect::validate( spec.grid, level, stage );
                EXPECT_TRUE( v.valid ) << "x=" << x << " level=" << level << " stage=" << stage;
                EXPECT_TRUE( isMirrorSymmetric( spec.grid ) );
                EXPECT_LE( v.totalEhp, LevelArchitect::maxEhpFor( level, stage ) );
            }
        }
    }
    // Mixed garbage in individual fields.
    const auto mixed = makeGenome( nan, inf, -inf, -5.0f, 99.0f, nan, inf, 0u );
    EXPECT_TRUE( LevelArchitect::validate( LevelArchitect::generate( 0, 0, mixed ).grid, 0, 0 ).valid );
    EXPECT_EQ( LevelArchitect::maxEhpFor( 0, 0 ), LevelArchitect::maxEhpFor( 1, 0 ) );
    EXPECT_EQ( LevelArchitect::maxEhpFor( 65535, 65535 ), LevelArchitect::maxEhpFor( 5, 4 ) );
}

TEST( LevelArchitectTest, ValidatorCatchesBrokenMaps )
{
    ASSERT_TRUE( LevelArchitect::validate( baselineGrid(), 1, 0 ).valid );

    // Row wider than the 800 px arena.
    {
        Grid g = baselineGrid();
        g[ 1 ].assign( 15, 0 );
        const auto v = LevelArchitect::validate( g, 1, 0 );
        EXPECT_FALSE( v.rowWidthsOk );
        EXPECT_FALSE( v.valid );
    }
    // Solid BLUE wall: no ceiling breach channel.
    {
        Grid g = baselineGrid();
        g[ 3 ].assign( 14, 7 );
        const auto v = LevelArchitect::validate( g, 5, 4 );
        EXPECT_FALSE( v.hasCeilingChannel );
        EXPECT_FALSE( v.valid );
    }
    // Diagonal BLUE gap: holes at (1, 4) and (2, 5) touch only at a corner (0 px horizontal
    // overlap), the 16 px ball cannot pass. The same wall with aligned holes is playable.
    {
        Grid g( 5, std::vector<int>( 14, 0 ) );
        g[ 0 ] = { 3, 3, 3, 2, 2, 2, 2, 0, 0, 0, 0, 0, 0, 0 };
        g[ 1 ].assign( 14, 7 );
        g[ 2 ].assign( 14, 7 );
        g[ 1 ][ 4 ] = 1;
        g[ 2 ][ 5 ] = 1;
        const auto v = LevelArchitect::validate( g, 5, 0 );
        EXPECT_FALSE( v.hasCeilingChannel );
        EXPECT_FALSE( v.valid );

        g[ 2 ][ 5 ] = 7;
        g[ 2 ][ 4 ] = 1;
        const auto aligned = LevelArchitect::validate( g, 5, 0 );
        EXPECT_TRUE( aligned.hasCeilingChannel );
        EXPECT_TRUE( aligned.valid );
    }
    // More than 85 live bricks.
    {
        Grid g( 9, std::vector<int>( 14, 1 ) );
        g[ 0 ][ 0 ] = 3;
        g[ 0 ][ 1 ] = 3;
        g[ 0 ][ 2 ] = 3;
        g[ 4 ][ 4 ] = 2;
        g[ 4 ][ 5 ] = 2;
        g[ 4 ][ 6 ] = 2;
        g[ 4 ][ 7 ] = 2;
        const auto v = LevelArchitect::validate( g, 5, 4 );
        EXPECT_GT( v.liveBricks, 85u );
        EXPECT_FALSE( v.valid );
    }
    // EHP above maxEhpFor( level, stage ) while the live count is legal.
    {
        Grid g = baselineGrid();
        g[ 4 ].assign( 14, 7 );
        g[ 3 ].assign( 14, 0 );
        g[ 3 ][ 0 ] = 7;
        g[ 3 ][ 13 ] = 7;
        const auto v = LevelArchitect::validate( g, 1, 1 );
        EXPECT_LE( v.liveBricks, LevelArchitect::maxLiveFor( 1, 1 ) );
        EXPECT_GT( v.totalEhp, LevelArchitect::maxEhpFor( 1, 1 ) );
        EXPECT_FALSE( v.valid );
    }
    // More than 50 % PURPLE on the bottom live row.
    {
        Grid g = baselineGrid();
        for ( std::size_t i = 0; i < 12; ++i )
            g[ 0 ][ i ] = ( g[ 0 ][ i ] == 3 ) ? 3 : 6;
        const auto v = LevelArchitect::validate( g, 3, 0 );
        EXPECT_FALSE( v.purpleBottomSafe );
        EXPECT_FALSE( v.valid );
    }
    // No YELLOW at all.
    {
        Grid g = baselineGrid();
        for ( auto& row : g )
            std::replace( row.begin(), row.end(), 3, 1 );
        const auto v = LevelArchitect::validate( g, 1, 0 );
        EXPECT_EQ( v.yellowCount, 0u );
        EXPECT_FALSE( v.valid );
    }
    // YELLOW in the upper half, too few rows, out-of-range code.
    {
        Grid g = baselineGrid();
        g[ 4 ][ 0 ] = 3;
        EXPECT_FALSE( LevelArchitect::validate( g, 1, 0 ).valid );
        Grid shortGrid = baselineGrid();
        shortGrid.pop_back();
        EXPECT_FALSE( LevelArchitect::validate( shortGrid, 1, 0 ).valid );
        Grid badCode = baselineGrid();
        badCode[ 1 ][ 3 ] = 42;
        EXPECT_FALSE( LevelArchitect::validate( badCode, 1, 0 ).valid );
    }
}

TEST( LevelArchitectTest, StaggeredHalfRowFitsArenaWidth )
{
    EXPECT_LE( LevelArchitect::kHalfWidthPx + LevelArchitect::kStaggeredFullCols * LevelArchitect::kBrickWidthPx,
               LevelArchitect::kArenaWidthPx );
    EXPECT_LE( LevelArchitect::kMaxCols * LevelArchitect::kBrickWidthPx, LevelArchitect::kArenaWidthPx );

    uint32_t staggeredRows = 0u;
    const auto genomes = cornerGenomes();
    for ( uint64_t seed = 0; seed < 100u; ++seed )
    {
        for ( unsigned short level = 1; level <= 5; ++level )
        {
            for ( unsigned short stage = 0; stage <= 4; ++stage )
            {
                const auto& genome = genomes[ seed % genomes.size() ];
                const auto spec = LevelArchitect::generate( level, stage, genome, seed );
                EXPECT_TRUE( isMirrorSymmetric( spec.grid ) );
                for ( const auto& row : spec.grid )
                {
                    EXPECT_LE( rowWidthPx( row ), LevelArchitect::kArenaWidthPx );
                    if ( !row.empty() && row.front() == BrickMechanics::kTypeHalf )
                    {
                        EXPECT_EQ( spec.archetype, LevelArchitect::Archetype::ChevronCascade );
                        ++staggeredRows;
                    }
                }
            }
        }
    }
    EXPECT_GT( staggeredRows, 0u );
}

TEST( LevelArchitectTest, StageZeroToFourEhpBudgetRespected )
{
    using namespace BrickMechanics;
    // HP escalation of the role bricks across stages.
    EXPECT_EQ( initialHpForType( kTypePurple, 1 ), 1u );
    EXPECT_EQ( initialHpForType( kTypePurple, 2 ), 2u );
    EXPECT_EQ( initialHpForType( kTypeOrange, 2 ), 1u );
    EXPECT_EQ( initialHpForType( kTypeOrange, 3 ), 2u );

    // Budget grows with level and stage, saturating at Stage 5 (index 4).
    for ( unsigned short level = 1; level <= 5; ++level )
    {
        for ( unsigned short stage = 1; stage <= 4; ++stage )
            EXPECT_GE( LevelArchitect::maxEhpFor( level, stage ), LevelArchitect::maxEhpFor( level, stage - 1 ) );
        EXPECT_EQ( LevelArchitect::maxEhpFor( level, 9 ), LevelArchitect::maxEhpFor( level, 4 ) );
    }
    EXPECT_EQ( LevelArchitect::maxEhpFor( 1, 0 ), 55u );

    // The validator counts stage-specific HP: the same map costs more on later stages.
    Grid g = baselineGrid();
    g[ 4 ].assign( 14, 5 );
    g[ 3 ][ 6 ] = 6;
    g[ 3 ][ 7 ] = 6;
    const auto v1 = LevelArchitect::validate( g, 5, 1 );
    const auto v2 = LevelArchitect::validate( g, 5, 2 );
    const auto v3 = LevelArchitect::validate( g, 5, 3 );
    EXPECT_EQ( v2.totalEhp, v1.totalEhp + 2u );
    EXPECT_EQ( v3.totalEhp, v2.totalEhp + 14u );

    // Generated maps account for that escalation exactly and stay within budget.
    const auto heavy = makeGenome( 1.0f, 1.0f, 0.5f, 1.0f, 0.5f, 0.0f, 0.3f );
    for ( unsigned short level = 1; level <= 5; ++level )
    {
        for ( unsigned short stage = 0; stage <= 4; ++stage )
        {
            for ( uint64_t seed = 0; seed < 10u; ++seed )
            {
                const auto spec = LevelArchitect::generate( level, stage, heavy, seed );
                EXPECT_EQ( spec.totalEhp, recomputeEhp( spec.grid, stage ) );
                EXPECT_TRUE( isMirrorSymmetric( spec.grid ) );
                EXPECT_LE( spec.totalEhp, LevelArchitect::maxEhpFor( level, stage ) );
            }
        }
    }
}

TEST( LevelArchitectTest, StaggeredRowSideGapsLinkSymmetrically )
{
    // A staggered BLUE wall (HALF lead + 13 full cells = 769.5 px) between two aligned BLUE walls.
    // Its 28.5 px left HALF gap and 30.5 px right arena gap are both ball-wide openings that
    // overlap the aligned edge columns 0 / 13 by 28.5 px.
    const auto wallGrid = []( std::size_t openCol ) {
        Grid g( 5, std::vector<int>( 14, 0 ) );
        g[ 1 ].assign( 14, 7 );
        g[ 1 ][ openCol ] = 0;
        g[ 2 ].assign( 14, 7 );
        g[ 2 ][ 0 ] = BrickMechanics::kTypeHalf;
        g[ 3 ].assign( 14, 7 );
        g[ 3 ][ openCol ] = 0;
        return g;
    };
    EXPECT_LE( rowWidthPx( wallGrid( 0 )[ 2 ] ), LevelArchitect::kArenaWidthPx );
    EXPECT_TRUE( LevelArchitect::validate( wallGrid( 0 ), 5, 4 ).hasCeilingChannel );
    EXPECT_TRUE( LevelArchitect::validate( wallGrid( 13 ), 5, 4 ).hasCeilingChannel );
    // Column 1 / 12 only meet full BLUE cells of the staggered wall.
    EXPECT_FALSE( LevelArchitect::validate( wallGrid( 1 ), 5, 4 ).hasCeilingChannel );
    EXPECT_FALSE( LevelArchitect::validate( wallGrid( 12 ), 5, 4 ).hasCeilingChannel );
}
