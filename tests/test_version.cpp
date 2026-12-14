#include <cstring>
#include <string>
#include <gtest/gtest.h>

#include "Common/Version.h"

TEST( Version, ComponentsAreNonNegative )
{
    EXPECT_GE( Version::majorVersion(), 0 );
    EXPECT_GE( Version::minorVersion(), 0 );
    EXPECT_GE( Version::patchVersion(), 0 );
    EXPECT_GE( Version::tweakVersion(), 0 );
}

TEST( Version, StringsAreNotEmpty )
{
    ASSERT_NE( Version::string(), nullptr );
    ASSERT_NE( Version::numeric(), nullptr );
    ASSERT_NE( Version::gitHash(), nullptr );
    EXPECT_GT( std::strlen( Version::string() ), 0u );
    EXPECT_GT( std::strlen( Version::numeric() ), 0u );
    EXPECT_GT( std::strlen( Version::gitHash() ), 0u );
}

TEST( Version, WindowTitleIsProductNameAndVersion )
{
    ASSERT_NE( Version::windowTitle(), nullptr );
    const std::string title = Version::windowTitle();
    EXPECT_EQ( title.rfind( "wxFortress ", 0 ), 0u );
    EXPECT_EQ( title, std::string( "wxFortress " ) + Version::string() );
}

TEST( Version, NumericMatchesComponents )
{
    const std::string expected = std::to_string( Version::majorVersion() ) + "." + std::to_string( Version::minorVersion() )
        + "." + std::to_string( Version::patchVersion() ) + "." + std::to_string( Version::tweakVersion() );
    EXPECT_EQ( std::string( Version::numeric() ), expected );
}

TEST( Version, StringStartsWithMajorMinorPatch )
{
    const std::string prefix = std::to_string( Version::majorVersion() ) + "." + std::to_string( Version::minorVersion() )
        + "." + std::to_string( Version::patchVersion() );
    EXPECT_EQ( std::string( Version::string() ).rfind( prefix, 0 ), 0u );
}

TEST( Version, ReleaseAndDirtyFlagsMatchString )
{
    const bool mentionsDirty = std::string( Version::string() ).find( "dirty)" ) != std::string::npos;
    EXPECT_EQ( Version::isDirty(), mentionsDirty );
    if ( Version::isRelease() )
        EXPECT_EQ( Version::tweakVersion(), 0 );
}
