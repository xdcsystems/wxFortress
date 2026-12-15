// Option C classic Stage 1 levels (resources/levels.txt) and the Bio-AI calibration Level 1.
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include <gtest/gtest.h>

#include "BioCuratorBridge.hpp"
#include "BrickMechanics.hpp"
#include "LevelArchitect.hpp"

#ifndef WXFORTRESS_SOURCE_DIR
#error "WXFORTRESS_SOURCE_DIR must point at the repository root"
#endif

namespace
{
    using LevelArchitect::Grid;
    using namespace BrickMechanics;

    std::string readLevelsFile()
    {
        std::ifstream in( std::string( WXFORTRESS_SOURCE_DIR ) + "/resources/levels.txt", std::ios::binary );
        return std::string( std::istreambuf_iterator<char>( in ), std::istreambuf_iterator<char>() );
    }

    std::string trim( const std::string& s )
    {
        // '\r' too: a CRLF working tree (core.autocrlf on Windows) parses like Tools::loadLevel.
        const auto b = s.find_first_not_of( " \t\r" );
        if ( b == std::string::npos )
            return {};
        const auto e = s.find_last_not_of( " \t\r" );
        return s.substr( b, e - b + 1u );
    }

    // Same grammar as Tools::loadLevel: "Level N" labels, rows of codes (row 0 = bottom), "End".
    std::map<int, Grid> parseLevels( const std::string& text, bool& sawEnd )
    {
        std::map<int, Grid> levels;
        std::istringstream lines( text );
        std::string line;
        int current = 0;
        sawEnd = false;
        while ( std::getline( lines, line ) )
        {
            const std::string t = trim( line );
            if ( t.rfind( "Level ", 0 ) == 0 )
            {
                current = std::stoi( t.substr( 6 ) );
                levels[ current ] = {};
                continue;
            }
            if ( t == "End" )
            {
                sawEnd = true;
                current = 0;
                continue;
            }
            if ( t.empty() || current == 0 )
            {
                current = 0;
                continue;
            }
            std::istringstream tok( t );
            std::vector<int> row;
            int code = 0;
            while ( tok >> code )
                row.push_back( code );
            levels[ current ].push_back( row );
        }
        return levels;
    }

    struct Counts
    {
        uint32_t live { 0 };
        uint32_t red { 0 };
        uint32_t blue { 0 };
        uint32_t purple { 0 };
        uint32_t yellow { 0 };
    };

    Counts countRoles( const Grid& g )
    {
        Counts c {};
        for ( const auto& row : g )
        {
            for ( const int code : row )
            {
                if ( !LevelArchitect::isLiveBrick( code ) )
                    continue;
                ++c.live;
                c.red += ( code == kTypeRed ) ? 1u : 0u;
                c.blue += ( code == kTypeBlue ) ? 1u : 0u;
                c.purple += ( code == kTypePurple ) ? 1u : 0u;
                c.yellow += ( code == kTypeYellow ) ? 1u : 0u;
            }
        }
        return c;
    }

    int at( const Grid& g, int r, int i )
    {
        if ( r < 0 || r >= static_cast<int>( g.size() ) || i < 0 || i >= static_cast<int>( g[ r ].size() ) )
            return kTypeNone;
        return g[ r ][ i ];
    }

    // Every RED cell touches another RED cell (same row or same column of an aligned row): the
    // reactive cells come in compact pairs that chain-blast.
    bool redsArePaired( const Grid& g )
    {
        for ( int r = 0; r < static_cast<int>( g.size() ); ++r )
        {
            for ( int i = 0; i < static_cast<int>( g[ r ].size() ); ++i )
            {
                if ( g[ r ][ i ] != kTypeRed )
                    continue;
                const bool paired = at( g, r, i - 1 ) == kTypeRed || at( g, r, i + 1 ) == kTypeRed ||
                                    at( g, r - 1, i ) == kTypeRed || at( g, r + 1, i ) == kTypeRed;
                if ( !paired )
                    return false;
            }
        }
        return true;
    }

    uint32_t countInRows( const Grid& g, int code, std::size_t rowLo, std::size_t rowHi )
    {
        uint32_t n = 0u;
        for ( std::size_t r = rowLo; r <= rowHi && r < g.size(); ++r )
            for ( const int c : g[ r ] )
                n += ( c == code ) ? 1u : 0u;
        return n;
    }

    // Aligned columns (no HALF lead) that are empty in every row, from the bottom row to the top one.
    std::vector<std::size_t> clearColumns( const Grid& g )
    {
        std::vector<std::size_t> cols;
        for ( std::size_t c = 0; c < LevelArchitect::kMaxCols; ++c )
        {
            bool clear = true;
            for ( const auto& row : g )
            {
                if ( !row.empty() && row.front() == kTypeHalf )
                    return {};
                if ( c < row.size() && row[ c ] != kTypeNone )
                    clear = false;
            }
            if ( clear )
                cols.push_back( c );
        }
        return cols;
    }

    struct Band
    {
        uint32_t lo;
        uint32_t hi;
    };

    bool inBand( uint32_t v, Band b )
    {
        return v >= b.lo && v <= b.hi;
    }
}

TEST( ClassicLevelsTest, FileIsAsciiLfAndKeepsLevelSyntax )
{
    const std::string text = readLevelsFile();
    ASSERT_FALSE( text.empty() );
    for ( const char ch : text )
    {
        const auto u = static_cast<unsigned char>( ch );
        EXPECT_LT( u, 0x80u );
#if !defined( _WIN32 )
        // Windows checkouts may convert to CRLF (core.autocrlf); the Git index stays LF-only
        // (scripts/check_static_gates.py EOL_FILES).
        EXPECT_NE( ch, '\r' );
#endif
    }
    EXPECT_NE( text.rfind( "\xEF\xBB\xBF", 0 ), 0u );

    bool sawEnd = false;
    const auto levels = parseLevels( text, sawEnd );
    EXPECT_TRUE( sawEnd );
    ASSERT_EQ( levels.size(), 5u );
    for ( int level = 1; level <= 5; ++level )
        ASSERT_EQ( levels.count( level ), 1u ) << "Level " << level;
}

TEST( ClassicLevelsTest, OptionCBudgetsRolesAndReachability )
{
    bool sawEnd = false;
    const auto levels = parseLevels( readLevelsFile(), sawEnd );
    ASSERT_EQ( levels.size(), 5u );

    // Option C (Stage 1): bricks, EHP, RED, BLUE, PURPLE, YELLOW bands.
    struct Spec
    {
        Band bricks;
        Band ehp;
        Band red;
        Band blue;
        Band purple;
        Band yellow;
    };
    const std::map<int, Spec> spec {
        { 1, { { 18, 22 }, { 18, 22 }, { 4, 4 }, { 0, 0 }, { 0, 0 }, { 3, 3 } } },
        { 2, { { 42, 46 }, { 50, 54 }, { 6, 8 }, { 6, 6 }, { 0, 6 }, { 4, 5 } } },
        { 3, { { 48, 52 }, { 54, 58 }, { 4, 4 }, { 4, 4 }, { 6, 8 }, { 4, 5 } } },
        { 4, { { 60, 66 }, { 72, 78 }, { 6, 8 }, { 6, 8 }, { 0, 10 }, { 5, 6 } } },
        { 5, { { 72, 78 }, { 88, 96 }, { 8, 10 }, { 12, 16 }, { 0, 10 }, { 6, 6 } } },
    };

    uint32_t prevEhp = 0u;
    for ( const auto& [ level, grid ] : levels )
    {
        const auto lvl = static_cast<unsigned short>( level );
        const Spec& s = spec.at( level );
        const Counts c = countRoles( grid );
        const auto v0 = LevelArchitect::validate( grid, lvl, 0 );

        EXPECT_TRUE( inBand( c.live, s.bricks ) ) << "L" << level << " bricks " << c.live;
        EXPECT_TRUE( inBand( v0.totalEhp, s.ehp ) ) << "L" << level << " EHP " << v0.totalEhp;
        EXPECT_TRUE( inBand( c.red, s.red ) ) << "L" << level << " RED " << c.red;
        EXPECT_TRUE( inBand( c.blue, s.blue ) ) << "L" << level << " BLUE " << c.blue;
        EXPECT_TRUE( inBand( c.purple, s.purple ) ) << "L" << level << " PURPLE " << c.purple;
        EXPECT_TRUE( inBand( c.yellow, s.yellow ) ) << "L" << level << " YELLOW " << c.yellow;

        // Shared ceilings: maxEhpFor( level, 0 ) = 55 / 70 / 85 / 100 / 115, 9 rows, 800 px rows.
        EXPECT_LE( v0.totalEhp, LevelArchitect::maxEhpFor( lvl, 0 ) ) << "L" << level;
        EXPECT_TRUE( v0.rowWidthsOk ) << "L" << level;
        EXPECT_GE( grid.size(), LevelArchitect::kMinRows );
        EXPECT_LE( grid.size(), LevelArchitect::kMaxRows );
        for ( const auto& row : grid )
            for ( const int code : row )
                EXPECT_TRUE( code >= kTypeNone && code <= kTypeHalf ) << "L" << level << " code " << code;

        // PURPLE stays at or under 15% and never dominates the bottom live row.
        EXPECT_LE( c.purple * 100u, c.live * LevelArchitect::kPurpleSharePercent ) << "L" << level;
        EXPECT_TRUE( v0.purpleBottomSafe ) << "L" << level;

        // RED cells come in compact chain-blast pairs.
        EXPECT_TRUE( redsArePaired( grid ) ) << "L" << level;

        // No soft-lock: the ceiling stays reachable on every stage's HP table.
        for ( unsigned short stage = 0; stage <= 4; ++stage )
            EXPECT_TRUE( LevelArchitect::validate( grid, lvl, stage ).hasCeilingChannel ) << "L" << level << " stage " << stage;

        // Monotonic difficulty curve (no inverted L2 / L3 cliff).
        EXPECT_GT( v0.totalEhp, prevEhp ) << "L" << level;
        prevEhp = v0.totalEhp;
    }

    // L1 calibration: the 3 YELLOW containers on the bottom row.
    const Grid& l1 = levels.at( 1 );
    EXPECT_EQ( countInRows( l1, kTypeYellow, 0u, 0u ), 3u );

    // L2: YELLOW on the lower rows only.
    const Grid& l2 = levels.at( 2 );
    EXPECT_EQ( countInRows( l2, kTypeYellow, l2.size() / 2u + 1u, l2.size() - 1u ), 0u );

    // L4: PURPLE in mid / upper rows only (the old 12/12 PURPLE bottom wall is gone).
    const Grid& l4 = levels.at( 4 );
    EXPECT_EQ( countInRows( l4, kTypePurple, 0u, l4.size() / 2u - 1u ), 0u );

    // L5 Citadel: two clear through-channels from the bottom row to the ceiling.
    const auto channels = clearColumns( levels.at( 5 ) );
    EXPECT_GE( channels.size(), 2u );
}

TEST( ClassicLevelsTest, BioCalibrationLevelOneStaysWithin24To32Ehp )
{
    EXPECT_EQ( LevelArchitect::maxEhpFor( 1, 0 ), 55u );
    EXPECT_EQ( LevelArchitect::generationMaxEhp( 1, 0 ), 32u );
    EXPECT_EQ( LevelArchitect::kCalibrationMinLive, LevelArchitect::kMinLiveBricks );
    EXPECT_EQ( LevelArchitect::kCalibrationMaxLive, 28u );
    // Only Stage 1 Level 1 is calibrated; every other budget is the shared ceiling.
    EXPECT_EQ( LevelArchitect::generationMaxEhp( 2, 0 ), LevelArchitect::maxEhpFor( 2, 0 ) );
    EXPECT_EQ( LevelArchitect::generationMaxEhp( 1, 1 ), LevelArchitect::maxEhpFor( 1, 1 ) );

    // Live target scales with the genome density inside [24, 28]; armor headroom with armorRatio.
    BioCurator::LevelGenome probe {};
    probe.density = 0.0f;
    EXPECT_EQ( LevelArchitect::calibrationLiveTarget( probe ), 24u );
    probe.density = 0.5f;
    EXPECT_EQ( LevelArchitect::calibrationLiveTarget( probe ), 26u );
    probe.density = 1.0f;
    EXPECT_EQ( LevelArchitect::calibrationLiveTarget( probe ), 28u );
    probe.density = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ( LevelArchitect::calibrationLiveTarget( probe ), 26u );
    probe.armorRatio = 0.0f;
    EXPECT_EQ( LevelArchitect::calibrationArmorAllowance( probe ), 0u );
    probe.armorRatio = 1.0f;
    EXPECT_EQ( LevelArchitect::calibrationArmorAllowance( probe ), 5u );

    BioCurator::LevelGenome neutral {};
    BioCurator::LevelGenome skilled {};
    skilled.density = 0.85f;
    skilled.armorRatio = 0.8f;
    skilled.redClusterRatio = 0.7f;
    skilled.purpleRatio = 0.6f;
    skilled.yellowRatio = 0.4f;
    skilled.tunnelOpenness = 0.2f;
    skilled.archetypeBias = 0.7f;
    BioCurator::LevelGenome struggling {};
    struggling.density = 0.2f;
    struggling.armorRatio = 0.1f;
    struggling.redClusterRatio = 0.6f;
    struggling.purpleRatio = 0.1f;
    struggling.yellowRatio = 0.9f;
    struggling.tunnelOpenness = 0.9f;
    struggling.archetypeBias = 0.2f;
    BioCurator::LevelGenome maxed {};
    maxed.density = 1.0f;
    maxed.armorRatio = 1.0f;
    maxed.redClusterRatio = 1.0f;
    maxed.purpleRatio = 1.0f;
    maxed.yellowRatio = 1.0f;
    maxed.archetypeBias = 0.5f;

    const auto rowHasLive = []( const std::vector<int>& row ) {
        for ( const int code : row )
            if ( LevelArchitect::isLiveBrick( code ) )
                return true;
        return false;
    };

    constexpr uint64_t kSeeds = 200u;
    const auto averageEhp = [ & ]( const BioCurator::LevelGenome& genome ) {
        double sum = 0.0;
        for ( uint64_t seed = 0; seed < kSeeds; ++seed )
        {
            const auto lvl = LevelArchitect::generate( 1, 0, genome, seed * 0x1234567ull + 17u );
            const auto v = LevelArchitect::validate( lvl.grid, 1, 0 );
            EXPECT_TRUE( v.valid ) << "seed " << seed;
            EXPECT_EQ( lvl.grid.size(), LevelArchitect::kMinRows ) << "seed " << seed;
            EXPECT_GE( v.totalEhp, 24u ) << "seed " << seed;
            EXPECT_LE( v.totalEhp, 32u ) << "seed " << seed;
            EXPECT_GE( v.liveBricks, 24u ) << "seed " << seed;
            EXPECT_LE( v.liveBricks, 28u ) << "seed " << seed;
            EXPECT_EQ( lvl.totalEhp, v.totalEhp );
            // RED stays a seasoning (<= 25%, never under the 4-cell minimum).
            EXPECT_LE( v.redCount, ( std::max )( LevelArchitect::kMinRed, v.liveBricks * 25u / 100u ) ) << "seed " << seed;
            // The fortress keeps its full height: no empty bottom or top row.
            EXPECT_TRUE( rowHasLive( lvl.grid.front() ) ) << "seed " << seed;
            EXPECT_TRUE( rowHasLive( lvl.grid.back() ) ) << "seed " << seed;
            sum += static_cast<double>( v.totalEhp );
        }
        return sum / static_cast<double>( kSeeds );
    };

    const double neutralEhp = averageEhp( neutral );
    const double skilledEhp = averageEhp( skilled );
    const double strugglingEhp = averageEhp( struggling );
    const double maxedEhp = averageEhp( maxed );
    // The genome still differentiates the calibration level.
    EXPECT_GE( skilledEhp - strugglingEhp, 3.0 ) << skilledEhp << " vs " << strugglingEhp;
    EXPECT_GT( neutralEhp, strugglingEhp );
    EXPECT_GT( maxedEhp, neutralEhp );

    // Default seed (the in-game one) too.
    for ( const auto& genome : { neutral, skilled, struggling, maxed } )
    {
        const auto lvl = LevelArchitect::generate( 1, 0, genome );
        const auto v = LevelArchitect::validate( lvl.grid, 1, 0 );
        EXPECT_TRUE( v.valid );
        EXPECT_GE( v.totalEhp, 24u );
        EXPECT_LE( v.totalEhp, 32u );
        EXPECT_TRUE( rowHasLive( lvl.grid.front() ) );
    }

    // Stage 1 Level 2 keeps the shared budget (no calibration leak into later levels).
    const auto l2 = LevelArchitect::generate( 2, 0, skilled );
    EXPECT_TRUE( LevelArchitect::validate( l2.grid, 2, 0 ).valid );
    EXPECT_GT( l2.totalEhp, LevelArchitect::kCalibrationMaxEhp );
}
