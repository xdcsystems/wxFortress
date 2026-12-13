# Runs a GoogleTest binary with a filter and fails when the filter selects no test.
# Equivalent of --gtest_fail_if_no_tests (googletest >= 1.15); the bundled googletest 1.13
# does not know that flag and would print its help text and exit 0 without running anything.
#
# Usage: cmake -DTEST_EXE=<binary> -DGTEST_FILTER=<filter> -P RunGTestRequireMatch.cmake
cmake_minimum_required( VERSION 3.14 )

if( NOT TEST_EXE OR NOT GTEST_FILTER )
    message( FATAL_ERROR "RunGTestRequireMatch.cmake: TEST_EXE and GTEST_FILTER are required" )
endif()

execute_process(
    COMMAND "${TEST_EXE}" "--gtest_filter=${GTEST_FILTER}" --gtest_list_tests
    OUTPUT_VARIABLE test_listing
    RESULT_VARIABLE list_result
)
if( NOT list_result EQUAL 0 )
    message( FATAL_ERROR "Listing tests of ${TEST_EXE} failed (exit code ${list_result})" )
endif()

# --gtest_list_tests prints "Suite." lines followed by "  TestName" lines. Count only tests
# that would run: skip DISABLED_ tests and every test of a DISABLED_ suite. CMake regexes
# have no negative lookahead, so the listing is scanned line by line.
string( REPLACE "\r" "" test_listing "${test_listing}" )
string( REPLACE ";" "\\;" test_listing "${test_listing}" )
string( REPLACE "\n" ";" listing_lines "${test_listing}" )
set( selected_count 0 )
set( in_disabled_suite FALSE )
foreach( line IN LISTS listing_lines )
    # Suite header: "Suite." (typed / parameterised suites add "  # TypeParam = ...").
    if( line MATCHES "^DISABLED_[^.]+\\.( |$)" )
        set( in_disabled_suite TRUE )
    elseif( line MATCHES "^[^ ].*\\.( |$)" )
        set( in_disabled_suite FALSE )
    elseif( line MATCHES "^  DISABLED_" )
        # disabled test: not counted
    elseif( line MATCHES "^  [^ ]" AND NOT in_disabled_suite )
        math( EXPR selected_count "${selected_count} + 1" )
    endif()
endforeach()
if( selected_count EQUAL 0 )
    message( FATAL_ERROR "Filter '${GTEST_FILTER}' selects no test in ${TEST_EXE}" )
endif()
message( STATUS "Filter '${GTEST_FILTER}' selects ${selected_count} test(s)" )

execute_process(
    COMMAND "${TEST_EXE}" "--gtest_filter=${GTEST_FILTER}"
    RESULT_VARIABLE run_result
)
if( NOT run_result EQUAL 0 )
    message( FATAL_ERROR "${TEST_EXE} --gtest_filter=${GTEST_FILTER} failed (exit code ${run_result})" )
endif()
