cmake_minimum_required(VERSION 3.14.7 FATAL_ERROR)

set( WXFORTRESS_TEST_COMMANDS )
set( WXFORTRESS_TEST_TARGETS )

# 1. Analytical BallPhysics GoogleTest suite (no GUI/OpenGL required)
if( TARGET GTest::gtest_main )
    include( GoogleTest )
    add_executable( ut_BallPhysics test_ball_physics.cpp test_hardware_audio.cpp test_frame_pacer.cpp test_intro_skip_hold.cpp test_resonance.cpp
        test_brick_mechanics.cpp
        test_skill_shot.cpp
        test_ai_protocols.cpp
        test_stage_director.cpp
        test_curator_voice.cpp
        test_sfx_queue.cpp
        test_music_decode_slots.cpp
        test_robot_tactics.cpp
        test_input_policy.cpp
        test_level_architect.cpp
        test_classic_levels.cpp
        test_version.cpp )
    target_compile_features( ut_BallPhysics PRIVATE cxx_std_17 )
    # test_classic_levels.cpp reads resources/levels.txt straight from the source tree.
    target_compile_definitions( ut_BallPhysics PRIVATE "WXFORTRESS_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"" )
    target_include_directories(
        ut_BallPhysics
        PRIVATE
        "${CMAKE_SOURCE_DIR}/src"
        "${CMAKE_SOURCE_DIR}/src/Common"
        "${CMAKE_SOURCE_DIR}/src/Shapes"
        "${CMAKE_SOURCE_DIR}/src/Video"
        "${CMAKE_SOURCE_DIR}/src/Sounds"
    )
    # test_music_decode_slots.cpp runs real std::thread producer / consumer scenarios.
    find_package( Threads REQUIRED )
    target_link_libraries( ut_BallPhysics PRIVATE GTest::gtest_main glm::glm wxFortress_version_lib Threads::Threads )
    gtest_discover_tests( ut_BallPhysics DISCOVERY_MODE PRE_TEST )

    list( APPEND WXFORTRESS_TEST_TARGETS ut_BallPhysics )
    list( APPEND WXFORTRESS_TEST_COMMANDS COMMAND $<TARGET_FILE:ut_BallPhysics> )
endif()

# 2. BioCore biophysical engine suite (headless, zero wx/GL/FFmpeg dependencies)
if( TARGET GTest::gtest_main AND TARGET wxfortress_biocore )
    include( GoogleTest )
    add_executable( ut_BioCore ut_BioCore.cpp ut_BioCoreStage2.cpp )
    target_compile_features( ut_BioCore PRIVATE cxx_std_17 )
    target_link_libraries( ut_BioCore PRIVATE wxfortress_biocore GTest::gtest_main )
    gtest_discover_tests( ut_BioCore DISCOVERY_MODE PRE_TEST )
    list( APPEND WXFORTRESS_TEST_TARGETS ut_BioCore )
    # Functional and biophysical checks only; the timing benchmark runs in run_perf below.
    list( APPEND WXFORTRESS_TEST_COMMANDS COMMAND $<TARGET_FILE:ut_BioCore> --gtest_filter=-Perf.* )

    # Timing benchmark (Perf.*), not part of the default build: an absolute ceiling in ms
    # depends on the machine. Ceiling: 250 ms on 64-bit, 1000 ms on 32-bit x86 Release
    # builds; BIOCORE_PERF_CEILING_MS overrides it (0 = report only).
    add_custom_target(
        run_perf
        COMMAND ${CMAKE_COMMAND} -DTEST_EXE=$<TARGET_FILE:ut_BioCore> -DGTEST_FILTER=Perf.*
                -P "${CMAKE_CURRENT_SOURCE_DIR}/RunGTestRequireMatch.cmake"
        DEPENDS ut_BioCore
        WORKING_DIRECTORY $<TARGET_FILE_DIR:ut_BioCore>
        COMMENT "Running the BioCore timing benchmark (ut_BioCore Perf.*)"
        USES_TERMINAL
        VERBATIM
    )
    add_dependencies( run_perf ut_BioCore )

    # BioCore Curator bridge (headless, always built with BioCore, whatever WXFORTRESS_ENABLE_BIOCORE
    # says for wxFortress): triple buffer, watchdog, persistence and the bounded game modulators.
    find_package( Threads REQUIRED )
    add_executable( ut_BioCoreCurator ut_BioCoreCurator.cpp "${CMAKE_SOURCE_DIR}/src/Shapes/BioCuratorBridge.cpp" )
    target_compile_features( ut_BioCoreCurator PRIVATE cxx_std_17 )
    target_compile_definitions( ut_BioCoreCurator PRIVATE WXFORTRESS_ENABLE_BIOCORE=1 )
    if( MSVC )
        target_compile_options( ut_BioCoreCurator PRIVATE /W4 )
    elseif( CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" )
        target_compile_options( ut_BioCoreCurator PRIVATE -Wall -Wextra )
    endif()
    target_include_directories(
        ut_BioCoreCurator
        PRIVATE
        "${CMAKE_SOURCE_DIR}/src"
        "${CMAKE_SOURCE_DIR}/src/Common"
        "${CMAKE_SOURCE_DIR}/src/Shapes"
    )
    target_link_libraries( ut_BioCoreCurator PRIVATE wxfortress_biocore GTest::gtest_main glm::glm Threads::Threads )
    gtest_discover_tests( ut_BioCoreCurator DISCOVERY_MODE PRE_TEST )
    list( APPEND WXFORTRESS_TEST_TARGETS ut_BioCoreCurator )
    list( APPEND WXFORTRESS_TEST_COMMANDS COMMAND $<TARGET_FILE:ut_BioCoreCurator> )
endif()

# 3. Full GoogleTest/GoogleMock integration suite (ut_Fortress)
if( TARGET GTest::gtest AND TARGET GTest::gmock )
    include( GoogleTest )

    set( NAME ut_Fortress )

    file( GLOB_RECURSE APP_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.cpp" )

    add_executable(
        ${NAME}
        entry.cpp
        TestApp.hpp
        memory_leak.h
        ${APP_SOURCES}
    )

    target_compile_features( ${NAME} PRIVATE cxx_std_17 )
    target_compile_definitions( ${NAME} PRIVATE WXFORTRESS_TESTING )
    if( WXFORTRESS_ENABLE_BIOCORE )
        find_package( Threads REQUIRED )
        target_compile_definitions( ${NAME} PRIVATE WXFORTRESS_ENABLE_BIOCORE=1 )
        target_link_libraries( ${NAME} PRIVATE wxfortress_biocore Threads::Threads )
    endif()

    if( MSVC )
        target_compile_definitions( ${NAME} PRIVATE $<$<CONFIG:Debug>:_CONSOLE> )
        set_target_properties( ${NAME} PROPERTIES COMPILE_FLAGS "/EHa" )
        set_target_properties( ${NAME} PROPERTIES LINK_FLAGS_DEBUG "/SUBSYSTEM:CONSOLE" )
        set_target_properties( ${NAME} PROPERTIES LINK_FLAGS_RELWITHDEBINFO "/SUBSYSTEM:CONSOLE" )
        target_link_options( ${NAME} PUBLIC -SAFESEH:NO )
    endif()

    target_include_directories(
        ${NAME}
        PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
        "${CMAKE_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/src"
        "${CMAKE_SOURCE_DIR}/external/glew-cmake/include"
        ${FFMPEG_INCLUDE_DIRS}
    )

    target_link_libraries(
        ${NAME}
        PRIVATE
        GTest::gtest
        GTest::gmock
        glm::glm
        wx::core
        wx::base
        wx::gl
        OpenAL::OpenAL
        FFmpeg::FFmpeg
        wxFortress_version_lib
    )

    if( WIN32 )
        target_link_libraries( ${NAME} PRIVATE libglew_shared dwmapi winmm )
    elseif( UNIX )
        if( TARGET glew )
            target_link_libraries( ${NAME} PRIVATE glew )
        elseif( TARGET libglew_shared )
            target_link_libraries( ${NAME} PRIVATE libglew_shared )
        else()
            target_link_libraries( ${NAME} PRIVATE GLEW )
        endif()
        target_link_libraries( ${NAME} PRIVATE ${WXFORTRESS_LINUX_EXTRA_LIBS} )
    endif()

    add_dependencies( ${NAME} ${CMAKE_PROJECT_NAME} )
    gtest_discover_tests( ${NAME} DISCOVERY_MODE PRE_TEST )

    list( APPEND WXFORTRESS_TEST_TARGETS ${NAME} )
    if( DEFINED ENV{CI} )
        # Headless CI runners only have software GDI OpenGL 1.1 (no GLSL shaders);
        # run the non-shader integration tests automatically during build.
        list( APPEND WXFORTRESS_TEST_COMMANDS
            COMMAND $<TARGET_FILE:${NAME}> --gtest_filter=TestFortress.App_Creation:TestFortress.Tools_*:TestFortress.Frame_Creation )
    else()
        list( APPEND WXFORTRESS_TEST_COMMANDS COMMAND $<TARGET_FILE:${NAME}> )
    endif()
endif()

# 4. Version resolution / formatting checks (cmake -P, no compiler needed).
list( APPEND WXFORTRESS_TEST_COMMANDS
    COMMAND ${CMAKE_COMMAND} "-DWXFORTRESS_TEST_TMP_DIR=${CMAKE_CURRENT_BINARY_DIR}/version_test"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/test_version_cmake.cmake" )

# Run ALL GoogleTest suites automatically on every default build (ut_BioCore without Perf.*).
# USES_TERMINAL gives the tests the console; the dependency on the main executable makes
# them start only after it is built, so they do not share the CPU with its compilation.
if( WXFORTRESS_TEST_TARGETS )
    add_custom_target(
        run_tests ALL
        ${WXFORTRESS_TEST_COMMANDS}
        DEPENDS ${WXFORTRESS_TEST_TARGETS}
        WORKING_DIRECTORY $<TARGET_FILE_DIR:${CMAKE_PROJECT_NAME}>
        COMMENT "Running ALL GoogleTest suites (ut_BallPhysics + ut_BioCore + ut_BioCoreCurator + ut_Fortress) and version checks"
        USES_TERMINAL
        VERBATIM
    )
    add_dependencies( run_tests ${WXFORTRESS_TEST_TARGETS} ${CMAKE_PROJECT_NAME} )
endif()
