cmake_minimum_required( VERSION 3.14.7 FATAL_ERROR )

# BioCore: self-contained multi-compartment biophysical core.
# Zero wxWidgets / OpenGL / FFmpeg dependencies. Can also be configured standalone
# (cmake -S external/BioCore -B <dir>) to build the library and ut_BioCore headless.
if( CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR )
    project( wxfortress_biocore LANGUAGES CXX )
    set( BIOCORE_STANDALONE ON )
    if( NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES )
        set( CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose Release or Debug" FORCE )
    endif()
else()
    set( BIOCORE_STANDALONE OFF )
endif()

set( BIOCORE_HEADERS
    include/BioCore/BioUnits.hpp
    include/BioCore/BioMath.hpp
    include/BioCore/BioTypes.hpp
    include/BioCore/BionCodec.hpp
    include/BioCore/BioSolvers.hpp
    include/BioCore/BioModifiers.hpp
    include/BioCore/BioBlueprints.hpp
    include/BioCore/BioEngine.hpp
    include/BioCore/BioPlasticity.hpp
    include/BioCore/BioCuratorBrain.hpp
)

# Private record types of the .cpp files (kept out of include/BioCore).
set( BIOCORE_PRIVATE_HEADERS
    src/BioModifiersDetail.hpp
    src/BioBlueprintsDetail.hpp
    src/BioEngineDetail.hpp
    src/BioCuratorBrainDetail.hpp
)

set( BIOCORE_SOURCES
    src/BionCodec.cpp
    src/BioSolvers.cpp
    src/BioModifiers.cpp
    src/BioBlueprints.cpp
    src/BioEngine.cpp
    src/BioPlasticity.cpp
    src/BioCuratorBrain.cpp
)

add_library( wxfortress_biocore STATIC ${BIOCORE_SOURCES} ${BIOCORE_HEADERS} ${BIOCORE_PRIVATE_HEADERS} )
add_library( wxfortress::biocore ALIAS wxfortress_biocore )

target_compile_features( wxfortress_biocore PUBLIC cxx_std_17 )
set_target_properties( wxfortress_biocore PROPERTIES CXX_EXTENSIONS OFF )
target_include_directories( wxfortress_biocore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include )
target_compile_definitions( wxfortress_biocore PRIVATE $<$<BOOL:${WIN32}>:NOMINMAX WIN32_LEAN_AND_MEAN> )

# IEEE-754 determinism. PUBLIC so inline BioMath.hpp code in consumers is compiled the same way.
# SSE2 only: never SSE4.2 / AVX (pre-SSE4.2 Win32 CPUs must run the binaries).
if( MSVC )
    target_compile_options( wxfortress_biocore PUBLIC $<$<COMPILE_LANGUAGE:CXX>:/fp:precise> )
    if( CMAKE_SIZEOF_VOID_P EQUAL 4 )
        target_compile_options( wxfortress_biocore PUBLIC $<$<COMPILE_LANGUAGE:CXX>:/arch:SSE2> )
    endif()
    target_compile_options( wxfortress_biocore PRIVATE /W4 )
elseif( CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" )
    if( WIN32 AND MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 4 )
        # -mstackrealign: Win32 callbacks only guarantee 4-byte stack alignment; SSE spills need 16.
        target_compile_options( wxfortress_biocore PUBLIC
            $<$<COMPILE_LANGUAGE:CXX>:-mfpmath=sse -msse2 -mstackrealign -fno-fast-math -ffp-contract=off> )
    elseif( CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i[3-6]86|x86)$" )
        if( CMAKE_SIZEOF_VOID_P EQUAL 4 )
            target_compile_options( wxfortress_biocore PUBLIC
                $<$<COMPILE_LANGUAGE:CXX>:-mfpmath=sse -msse2 -fno-fast-math -ffp-contract=off> )
        else()
            target_compile_options( wxfortress_biocore PUBLIC
                $<$<COMPILE_LANGUAGE:CXX>:-msse2 -fno-fast-math -ffp-contract=off> )
        endif()
    else()
        target_compile_options( wxfortress_biocore PUBLIC
            $<$<COMPILE_LANGUAGE:CXX>:-fno-fast-math -ffp-contract=off> )
    endif()
    target_compile_options( wxfortress_biocore PRIVATE -Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion )
endif()

source_group( TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${BIOCORE_SOURCES} ${BIOCORE_HEADERS} ${BIOCORE_PRIVATE_HEADERS} )

# Standalone: library + ut_BioCore against the vendored googletest (headless containers).
if( BIOCORE_STANDALONE )
    option( BIOCORE_BUILD_TESTS "Build ut_BioCore in standalone mode" ON )
    set( _biocore_gtest_dir "${CMAKE_CURRENT_SOURCE_DIR}/../googletest" )
    set( _biocore_test_src "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/ut_BioCore.cpp" )
    set( _biocore_stage2_src "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/ut_BioCoreStage2.cpp" )
    if( BIOCORE_BUILD_TESTS AND EXISTS "${_biocore_gtest_dir}/CMakeLists.txt" AND EXISTS "${_biocore_test_src}"
        AND EXISTS "${_biocore_stage2_src}" )
        enable_testing()
        if( WIN32 )
            set( gtest_force_shared_crt ON CACHE BOOL "Always use msvcrt.dll" FORCE )
        endif()
        set( INSTALL_GTEST OFF CACHE BOOL "" FORCE )
        set( BUILD_GMOCK OFF CACHE BOOL "" FORCE )
        add_subdirectory( "${_biocore_gtest_dir}" "${CMAKE_CURRENT_BINARY_DIR}/googletest" )
        include( GoogleTest )
        add_executable( ut_BioCore "${_biocore_test_src}" "${_biocore_stage2_src}" )
        target_compile_features( ut_BioCore PRIVATE cxx_std_17 )
        target_link_libraries( ut_BioCore PRIVATE wxfortress_biocore GTest::gtest_main )
        gtest_discover_tests( ut_BioCore DISCOVERY_MODE PRE_TEST )
    endif()
endif()
