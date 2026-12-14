#pragma once

// Build version of wxFortress. The definitions are generated into the build directory
// (generated/Common/Version.cpp from src/Common/Version.cpp.in) on every build, so a new commit
// or tag only recompiles that one file.
namespace Version
{
    int majorVersion() noexcept;
    int minorVersion() noexcept;
    int patchVersion() noexcept;
    int tweakVersion() noexcept;
    bool isRelease() noexcept;
    bool isDirty() noexcept;
    const char* string() noexcept;
    const char* windowTitle() noexcept;
    const char* numeric() noexcept;
    const char* gitHash() noexcept;
}
