# Version resolution tests: cmake -P tests/test_version_cmake.cmake
#   -DWXFORTRESS_TEST_TMP_DIR=<dir>  scratch directory for the integration checks (optional)
# Pure formatter checks run in-process; FATAL_ERROR and file-generation checks run in child
# ${CMAKE_COMMAND} -P processes.
cmake_minimum_required( VERSION 3.14.7 )

get_filename_component( _repo_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE )
include( "${_repo_root}/cmake/Version.cmake" )

# Child mode: one formatter call with the given override / VERSION content (expected to fail).
if( DEFINED WXF_CHILD_OVERRIDE OR DEFINED WXF_CHILD_BASE )
    wxfortress_format_version(
        BASE_VERSION "${WXF_CHILD_BASE}"
        DESCRIBE_OUTPUT ""
        REV_PARSE_OUTPUT ""
        VERSION_OVERRIDE "${WXF_CHILD_OVERRIDE}"
        IS_DIRTY 0
    )
    message( "child resolved ${WXFORTRESS_VERSION_STRING}" )
    return()
endif()

set( _failures 0 )
set( _checks 0 )

macro( expect_eq _name _actual _expected )
    math( EXPR _checks "${_checks} + 1" )
    if( NOT "${_actual}" STREQUAL "${_expected}" )
        message( SEND_ERROR "FAIL [${_case}] ${_name}: got '${_actual}', expected '${_expected}'" )
        math( EXPR _failures "${_failures} + 1" )
    endif()
endmacro()

# check_format( <case> <base> <describe> <rev-parse> <override> <dirty>
#               <string> <debian> <rc major,minor,patch,tweak> <rc fileflags> <is_release> <is_shallow> )
function( check_format _case _base _describe _rev _override _dirty
          _string _debian _rc _fileflags _is_release _is_shallow )
    wxfortress_format_version(
        BASE_VERSION "${_base}"
        DESCRIBE_OUTPUT "${_describe}"
        REV_PARSE_OUTPUT "${_rev}"
        VERSION_OVERRIDE "${_override}"
        IS_DIRTY "${_dirty}"
    )
    expect_eq( "string" "${WXFORTRESS_VERSION_STRING}" "${_string}" )
    expect_eq( "window title" "${WXFORTRESS_VERSION_WINDOW_TITLE}" "wxFortress ${_string}" )
    expect_eq( "debian" "${WXFORTRESS_VERSION_DEBIAN}" "${_debian}" )
    expect_eq( "rc version"
        "${WXFORTRESS_RC_MAJOR},${WXFORTRESS_RC_MINOR},${WXFORTRESS_RC_PATCH},${WXFORTRESS_RC_TWEAK}" "${_rc}" )
    expect_eq( "rc fileflags" "${WXFORTRESS_RC_FILEFLAGS}" "${_fileflags}" )
    expect_eq( "is_release" "${WXFORTRESS_VERSION_IS_RELEASE}" "${_is_release}" )
    expect_eq( "is_shallow" "${WXFORTRESS_VERSION_IS_SHALLOW}" "${_is_shallow}" )
    if( NOT "${WXFORTRESS_VERSION_DEBIAN}" MATCHES "^[0-9][A-Za-z0-9.+~]*$" )
        expect_eq( "debian is native" "${WXFORTRESS_VERSION_DEBIAN}" "<no hyphen>" )
    endif()
    set( _checks ${_checks} PARENT_SCOPE )
    set( _failures ${_failures} PARENT_SCOPE )
    foreach( _var WXFORTRESS_VERSION_MAJOR WXFORTRESS_VERSION_MINOR WXFORTRESS_VERSION_PATCH WXFORTRESS_VERSION_TWEAK
                  WXFORTRESS_VERSION_PRERELEASE WXFORTRESS_VERSION_NUMERIC WXFORTRESS_GIT_HASH
                  WXFORTRESS_VERSION_IS_DIRTY WXFORTRESS_VERSION_SOURCE )
        set( ${_var} "${${_var}}" PARENT_SCOPE )
    endforeach()
endfunction()

# 1. Exact release tag.
check_format( "release tag" "1.4.0" "v1.5.0-0-g95eecd6" "" "" 0
    "1.5.0" "1.5.0" "1,5,0,0" "0x0L" 1 0 )
set( _case "release tag" )
expect_eq( "numeric" "${WXFORTRESS_VERSION_NUMERIC}" "1.5.0.0" )
expect_eq( "hash" "${WXFORTRESS_GIT_HASH}" "95eecd6" )
expect_eq( "source" "${WXFORTRESS_VERSION_SOURCE}" "git" )

# 2. Prerelease tag.
check_format( "prerelease tag" "1.4.0" "v1.5.0-rc.1-0-g95eecd6" "" "" 0
    "1.5.0-rc.1" "1.5.0~rc.1" "1,5,0,0" "VS_FF_PRERELEASE" 0 0 )
set( _case "prerelease tag" )
expect_eq( "prerelease" "${WXFORTRESS_VERSION_PRERELEASE}" "rc.1" )

# 3. Hyphenated prerelease tag.
check_format( "hyphenated prerelease" "1.4.0" "v1.5.0-alpha-1-0-gabcdef0" "" "" 0
    "1.5.0-alpha-1" "1.5.0~alpha.1" "1,5,0,0" "VS_FF_PRERELEASE" 0 0 )
set( _case "hyphenated prerelease" )
expect_eq( "prerelease" "${WXFORTRESS_VERSION_PRERELEASE}" "alpha-1" )

# 4. Development commits after a release tag.
check_format( "dev after release" "1.4.0" "v1.4.0-8-g95eecd6" "" "" 0
    "1.4.0+8 (95eecd6)" "1.4.0+git8.95eecd6" "1,4,0,8" "VS_FF_PRERELEASE" 0 0 )
set( _case "dev after release" )
expect_eq( "numeric" "${WXFORTRESS_VERSION_NUMERIC}" "1.4.0.8" )
expect_eq( "tweak" "${WXFORTRESS_VERSION_TWEAK}" "8" )

# 5. Development commits after a prerelease tag.
check_format( "dev after prerelease" "1.4.0" "v1.5.0-rc.1-3-g95eecd6" "" "" 0
    "1.5.0-rc.1+3 (95eecd6)" "1.5.0~rc.1+git3.95eecd6" "1,5,0,3" "VS_FF_PRERELEASE" 0 0 )

# 6. Development commits after a hyphenated prerelease tag.
check_format( "dev after hyphenated prerelease" "1.4.0" "v1.5.0-alpha-1-3-g95eecd6" "" "" 0
    "1.5.0-alpha-1+3 (95eecd6)" "1.5.0~alpha.1+git3.95eecd6" "1,5,0,3" "VS_FF_PRERELEASE" 0 0 )

# 7. Legacy v.MAJOR.MINOR.PATCH tag.
check_format( "legacy tag" "1.4.0" "v.1.0.1-17-g6da980f" "" "" 0
    "1.0.1+17 (6da980f)" "1.0.1+git17.6da980f" "1,0,1,17" "VS_FF_PRERELEASE" 0 0 )

# 8. Dirty trees.
check_format( "dirty dev" "1.4.0" "v1.4.0-8-g95eecd6" "" "" 1
    "1.4.0+8 (95eecd6-dirty)" "1.4.0+git8.95eecd6+dirty" "1,4,0,8" "VS_FF_PRERELEASE" 0 0 )
set( _case "dirty dev" )
expect_eq( "is_dirty" "${WXFORTRESS_VERSION_IS_DIRTY}" "1" )
check_format( "dirty release" "1.4.0" "v1.5.0-0-g95eecd6" "" "" 1
    "1.5.0 (dirty)" "1.5.0+dirty" "1,5,0,0" "VS_FF_PRERELEASE" 1 0 )
check_format( "dirty prerelease" "1.4.0" "v1.5.0-rc.1-0-g95eecd6" "" "" 1
    "1.5.0-rc.1 (dirty)" "1.5.0~rc.1+dirty" "1,5,0,0" "VS_FF_PRERELEASE" 0 0 )

# 9. Shallow clone without tags: VERSION + rev-parse.
check_format( "shallow" "1.4.0" "" "95EECD6" "" 0
    "1.4.0-dev (95eecd6)" "1.4.0+git0.95eecd6" "1,4,0,0" "VS_FF_PRERELEASE" 0 1 )
set( _case "shallow" )
expect_eq( "source" "${WXFORTRESS_VERSION_SOURCE}" "shallow" )
expect_eq( "hash" "${WXFORTRESS_GIT_HASH}" "95eecd6" )
check_format( "shallow dirty" "1.4.0\n" "" "95eecd6" "" 1
    "1.4.0-dev (95eecd6-dirty)" "1.4.0+git0.95eecd6+dirty" "1,4,0,0" "VS_FF_PRERELEASE" 0 1 )

# 10. Tarball: no Git information at all (dirty flag is meaningless there).
check_format( "tarball" "1.4.0" "" "" "" 0
    "1.4.0" "1.4.0" "1,4,0,0" "0x0L" 1 0 )
set( _case "tarball" )
expect_eq( "hash" "${WXFORTRESS_GIT_HASH}" "unknown" )
expect_eq( "source" "${WXFORTRESS_VERSION_SOURCE}" "tarball" )
check_format( "tarball ignores dirty" "1.4.0" "" "" "" 1
    "1.4.0" "1.4.0" "1,4,0,0" "0x0L" 1 0 )

# 11. Unrecognised describe output (leading zero, too many digits) falls back to VERSION.
check_format( "describe leading zero" "1.4.0" "v1.08.0-2-g95eecd6" "" "" 0
    "1.4.0" "1.4.0" "1,4,0,0" "0x0L" 1 0 )
check_format( "describe ten digits" "1.4.0" "v1234567890.0.0-2-g95eecd6" "95eecd6" "" 0
    "1.4.0-dev (95eecd6)" "1.4.0+git0.95eecd6" "1,4,0,0" "VS_FF_PRERELEASE" 0 1 )

# 12. Overrides (Git output is ignored, dirty flag too).
check_format( "override" "1.4.0" "v1.4.0-8-g95eecd6" "95eecd6" "1.5.0" 1
    "1.5.0" "1.5.0" "1,5,0,0" "0x0L" 1 0 )
set( _case "override" )
expect_eq( "hash" "${WXFORTRESS_GIT_HASH}" "override" )
expect_eq( "is_dirty" "${WXFORTRESS_VERSION_IS_DIRTY}" "0" )
expect_eq( "source" "${WXFORTRESS_VERSION_SOURCE}" "override" )
check_format( "override with v" "" "" "" "v2.0.10" 0
    "2.0.10" "2.0.10" "2,0,10,0" "0x0L" 1 0 )
check_format( "override prerelease" "" "" "" "v1.5.0-rc.1" 0
    "1.5.0-rc.1" "1.5.0~rc.1" "1,5,0,0" "VS_FF_PRERELEASE" 0 0 )
check_format( "override hyphenated prerelease" "" "" "" "1.5.0-alpha-1" 0
    "1.5.0-alpha-1" "1.5.0~alpha.1" "1,5,0,0" "VS_FF_PRERELEASE" 0 0 )
check_format( "override max component" "" "" "" "999999999.0.0" 0
    "999999999.0.0" "999999999.0.0" "65535,0,0,0" "0x0L" 1 0 )

# 13. .rc components are clamped to 65535.
check_format( "rc tweak clamp" "1.4.0" "v1.4.0-70000-g95eecd6" "" "" 0
    "1.4.0+70000 (95eecd6)" "1.4.0+git70000.95eecd6" "1,4,0,65535" "VS_FF_PRERELEASE" 0 0 )
set( _case "rc tweak clamp" )
expect_eq( "numeric keeps real tweak" "${WXFORTRESS_VERSION_NUMERIC}" "1.4.0.70000" )
check_format( "rc all clamp" "1.4.0" "v70000.65536.65535-70000-g95eecd6" "" "" 0
    "70000.65536.65535+70000 (95eecd6)" "70000.65536.65535+git70000.95eecd6" "65535,65535,65535,65535"
    "VS_FF_PRERELEASE" 0 0 )

# 14. Debian ordering (when dpkg is available): prerelease < release < dev < dirty dev.
find_program( _dpkg dpkg )
if( _dpkg )
    foreach( _pair
        "1.5.0~rc.1|1.5.0" "1.5.0~rc.1+git3.95eecd6|1.5.0" "1.5.0~alpha.1|1.5.0~rc.1"
        "1.4.0|1.4.0+git0.95eecd6" "1.4.0+git0.95eecd6|1.4.0+git8.95eecd6" "1.4.0+git8.95eecd6|1.4.0+git8.95eecd6+dirty"
        "1.4.0+git8.95eecd6|1.5.0~rc.1" )
        string( REPLACE "|" ";" _pair "${_pair}" )
        list( GET _pair 0 _lower )
        list( GET _pair 1 _higher )
        execute_process( COMMAND "${_dpkg}" --compare-versions "${_lower}" lt "${_higher}" RESULT_VARIABLE _rc )
        set( _case "dpkg order" )
        expect_eq( "${_lower} < ${_higher}" "${_rc}" "0" )
    endforeach()
endif()

# 15. Invalid input is a FATAL_ERROR (checked in child processes).
foreach( _bad "1.5" "1.08.0" "01.0.0" "1.0.0.0" "1.5.0-" "1.5.0-rc_1" "1.5.0+meta" "V1.5.0" "vv1.0.0" "1234567890.0.0" "x" )
    execute_process(
        COMMAND "${CMAKE_COMMAND}" "-DWXF_CHILD_OVERRIDE=${_bad}" -P "${CMAKE_CURRENT_LIST_FILE}"
        RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_VARIABLE _err
    )
    set( _case "invalid override '${_bad}'" )
    if( _rc EQUAL 0 )
        expect_eq( "child exit code" "${_rc}" "non-zero" )
    endif()
    if( NOT _err MATCHES "Invalid WXFORTRESS_VERSION_OVERRIDE" )
        expect_eq( "error message" "${_err}" "Invalid WXFORTRESS_VERSION_OVERRIDE ..." )
    endif()
endforeach()
foreach( _bad "" "1.4" "1.04.0" "1.4.0-rc.1" )
    execute_process(
        COMMAND "${CMAKE_COMMAND}" "-DWXF_CHILD_BASE=${_bad}" -P "${CMAKE_CURRENT_LIST_FILE}"
        RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_QUIET
    )
    set( _case "invalid VERSION '${_bad}'" )
    if( _rc EQUAL 0 )
        expect_eq( "child exit code" "${_rc}" "non-zero" )
    endif()
endforeach()

# 16. End-to-end GenerateVersion.cmake runs on scratch source trees.
if( DEFINED WXFORTRESS_TEST_TMP_DIR AND NOT "${WXFORTRESS_TEST_TMP_DIR}" STREQUAL "" )
    set( _tmp_root "${WXFORTRESS_TEST_TMP_DIR}" )
else()
    set( _tmp_root "$ENV{TMPDIR}" )
    if( "${_tmp_root}" STREQUAL "" )
        set( _tmp_root "$ENV{TEMP}" )
    endif()
    if( "${_tmp_root}" STREQUAL "" )
        set( _tmp_root "/tmp" )
    endif()
endif()
string( RANDOM LENGTH 8 _suffix )
file( TO_CMAKE_PATH "${_tmp_root}/wxfortress_version_${_suffix}" _tmp )
file( REMOVE_RECURSE "${_tmp}" )

# Copies the templates into <dir> and writes VERSION.
function( make_source_tree _dir _version )
    foreach( _template src/Common/Version.cpp.in cmake/wxFortress_version.txt.in resources/wxFortress.rc.in )
        get_filename_component( _sub "${_template}" DIRECTORY )
        file( COPY "${_repo_root}/${_template}" DESTINATION "${_dir}/${_sub}" )
    endforeach()
    file( WRITE "${_dir}/VERSION" "${_version}\n" )
endfunction()

# Runs GenerateVersion.cmake on <src> into <src>/build; extra arguments are passed as -D options.
function( run_generate _src _result_var )
    execute_process(
        COMMAND "${CMAKE_COMMAND}"
            "-DWXFORTRESS_SOURCE_DIR=${_src}"
            "-DWXFORTRESS_BINARY_DIR=${_src}/build"
            "-DWXFORTRESS_GENERATE_RC=1"
            ${ARGN}
            -P "${_repo_root}/cmake/GenerateVersion.cmake"
        RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err
    )
    if( NOT _rc EQUAL 0 )
        message( SEND_ERROR "GenerateVersion.cmake failed for ${_src}: ${_out}${_err}" )
    endif()
    set( ${_result_var} "${_rc}" PARENT_SCOPE )
endfunction()

# 16a. Tarball (no .git): VERSION wins.
make_source_tree( "${_tmp}/tarball" "1.4.0" )
run_generate( "${_tmp}/tarball" _rc "-DGIT_EXECUTABLE=" "-DWXFORTRESS_VERSION_OVERRIDE=" "-DWXFORTRESS_VERSION_DIRTY_CHECK=ON" )
set( _case "integration tarball" )
expect_eq( "exit code" "${_rc}" "0" )
if( EXISTS "${_tmp}/tarball/build/wxFortress_version.txt" )
    file( READ "${_tmp}/tarball/build/wxFortress_version.txt" _txt )
    expect_eq( "version.txt" "${_txt}"
        "WXFORTRESS_VERSION_STRING=\"1.4.0\"\nWXFORTRESS_VERSION_DEBIAN=\"1.4.0\"\nWXFORTRESS_VERSION_NUMERIC=\"1.4.0.0\"\n" )
    file( READ "${_tmp}/tarball/build/generated/Common/Version.cpp" _cpp )
    if( NOT _cpp MATCHES "return \"wxFortress 1\\.4\\.0\";" OR NOT _cpp MATCHES "return \\( 1 != 0 \\);" )
        expect_eq( "Version.cpp content" "${_cpp}" "<window title and isRelease>" )
    endif()
    file( READ "${_tmp}/tarball/build/generated/wxFortress.rc" _rcfile )
    if( NOT _rcfile MATCHES "FILEVERSION 1,4,0,0\n" OR NOT _rcfile MATCHES "FILEFLAGS 0x0L\n" )
        expect_eq( "wxFortress.rc content" "${_rcfile}" "<FILEVERSION 1,4,0,0 and FILEFLAGS 0x0L>" )
    endif()
    if( _cpp MATCHES "\r" OR _txt MATCHES "\r" OR _rcfile MATCHES "\r" )
        expect_eq( "LF line endings" "CR found" "LF only" )
    endif()
else()
    expect_eq( "version.txt exists" "missing" "present" )
endif()

# 16b. Override on the same tree; the output changes in place.
run_generate( "${_tmp}/tarball" _rc "-DWXFORTRESS_VERSION_OVERRIDE=v1.5.0-rc.1" )
set( _case "integration override" )
if( EXISTS "${_tmp}/tarball/build/wxFortress_version.txt" )
    file( READ "${_tmp}/tarball/build/wxFortress_version.txt" _txt )
    expect_eq( "version.txt" "${_txt}"
        "WXFORTRESS_VERSION_STRING=\"1.5.0-rc.1\"\nWXFORTRESS_VERSION_DEBIAN=\"1.5.0~rc.1\"\nWXFORTRESS_VERSION_NUMERIC=\"1.5.0.0\"\n" )
    file( READ "${_tmp}/tarball/build/generated/wxFortress.rc" _rcfile )
    if( NOT _rcfile MATCHES "FILEFLAGS VS_FF_PRERELEASE\n" )
        expect_eq( "wxFortress.rc fileflags" "${_rcfile}" "<FILEFLAGS VS_FF_PRERELEASE>" )
    endif()
endif()

# 16c. Invalid override fails the generation step.
execute_process(
    COMMAND "${CMAKE_COMMAND}"
        "-DWXFORTRESS_SOURCE_DIR=${_tmp}/tarball"
        "-DWXFORTRESS_BINARY_DIR=${_tmp}/tarball/build"
        "-DWXFORTRESS_VERSION_OVERRIDE=1.08.0"
        -P "${_repo_root}/cmake/GenerateVersion.cmake"
    RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_QUIET
)
set( _case "integration invalid override" )
if( _rc EQUAL 0 )
    expect_eq( "exit code" "${_rc}" "non-zero" )
endif()

# 16d. Real Git repository (skipped when git is not installed).
find_program( _git NAMES git )
if( _git )
    set( _repo "${_tmp}/repo" )
    make_source_tree( "${_repo}" "1.4.0" )
    set( _gitc "${_git}" -c user.name=wxFortress -c user.email=wxfortress@example.invalid
        -c commit.gpgsign=false -c tag.gpgsign=false -c core.autocrlf=false )
    set( _git_ok TRUE )
    foreach( _step "init;-q" "add;-A" "commit;-q;-m;one" )
        execute_process( COMMAND ${_gitc} ${_step} WORKING_DIRECTORY "${_repo}"
            RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_QUIET )
        if( NOT _rc EQUAL 0 )
            set( _git_ok FALSE )
        endif()
    endforeach()
    if( _git_ok )
        execute_process( COMMAND ${_gitc} rev-parse --short=7 HEAD WORKING_DIRECTORY "${_repo}"
            OUTPUT_VARIABLE _sha OUTPUT_STRIP_TRAILING_WHITESPACE )

        # No tag yet: shallow-clone style version.
        run_generate( "${_repo}" _rc "-DGIT_EXECUTABLE=${_git}" "-DWXFORTRESS_VERSION_DIRTY_CHECK=ON" )
        file( STRINGS "${_repo}/build/wxFortress_version.txt" _lines )
        set( _case "git without tag" )
        expect_eq( "version.txt string" "${_lines}"
            "WXFORTRESS_VERSION_STRING=\"1.4.0-dev (${_sha})\";WXFORTRESS_VERSION_DEBIAN=\"1.4.0+git0.${_sha}\";WXFORTRESS_VERSION_NUMERIC=\"1.4.0.0\"" )

        # Exact tag.
        execute_process( COMMAND ${_gitc} tag v1.5.0 WORKING_DIRECTORY "${_repo}" OUTPUT_QUIET ERROR_QUIET )
        run_generate( "${_repo}" _rc "-DGIT_EXECUTABLE=${_git}" "-DWXFORTRESS_VERSION_DIRTY_CHECK=ON" )
        file( STRINGS "${_repo}/build/wxFortress_version.txt" _lines LIMIT_COUNT 1 )
        set( _case "git exact tag" )
        expect_eq( "version.txt string" "${_lines}" "WXFORTRESS_VERSION_STRING=\"1.5.0\"" )

        # Untracked files (the build directory) do not make the tree dirty; modified tracked files do.
        file( APPEND "${_repo}/VERSION" "\n" )
        run_generate( "${_repo}" _rc "-DGIT_EXECUTABLE=${_git}" "-DWXFORTRESS_VERSION_DIRTY_CHECK=ON" )
        file( STRINGS "${_repo}/build/wxFortress_version.txt" _lines LIMIT_COUNT 2 )
        set( _case "git dirty" )
        expect_eq( "version.txt" "${_lines}"
            "WXFORTRESS_VERSION_STRING=\"1.5.0 (dirty)\";WXFORTRESS_VERSION_DEBIAN=\"1.5.0+dirty\"" )
        run_generate( "${_repo}" _rc "-DGIT_EXECUTABLE=${_git}" "-DWXFORTRESS_VERSION_DIRTY_CHECK=OFF" )
        file( STRINGS "${_repo}/build/wxFortress_version.txt" _lines LIMIT_COUNT 1 )
        set( _case "git dirty check off" )
        expect_eq( "version.txt string" "${_lines}" "WXFORTRESS_VERSION_STRING=\"1.5.0\"" )

        # Commit after the tag; git is looked up on its own when GIT_EXECUTABLE is empty or NOTFOUND.
        execute_process( COMMAND ${_gitc} commit -q -a -m two WORKING_DIRECTORY "${_repo}" OUTPUT_QUIET ERROR_QUIET )
        execute_process( COMMAND ${_gitc} rev-parse --short=7 HEAD WORKING_DIRECTORY "${_repo}"
            OUTPUT_VARIABLE _sha OUTPUT_STRIP_TRAILING_WHITESPACE )
        run_generate( "${_repo}" _rc "-DGIT_EXECUTABLE=GIT_EXECUTABLE-NOTFOUND" "-DWXFORTRESS_VERSION_DIRTY_CHECK=ON" )
        file( STRINGS "${_repo}/build/wxFortress_version.txt" _lines LIMIT_COUNT 2 )
        set( _case "git dev commit" )
        expect_eq( "version.txt" "${_lines}"
            "WXFORTRESS_VERSION_STRING=\"1.5.0+1 (${_sha})\";WXFORTRESS_VERSION_DEBIAN=\"1.5.0+git1.${_sha}\"" )

        # Prerelease tag on top.
        execute_process( COMMAND ${_gitc} tag v1.6.0-rc.1 WORKING_DIRECTORY "${_repo}" OUTPUT_QUIET ERROR_QUIET )
        run_generate( "${_repo}" _rc "-DGIT_EXECUTABLE=${_git}" )
        file( STRINGS "${_repo}/build/wxFortress_version.txt" _lines LIMIT_COUNT 2 )
        set( _case "git prerelease tag" )
        expect_eq( "version.txt" "${_lines}"
            "WXFORTRESS_VERSION_STRING=\"1.6.0-rc.1\";WXFORTRESS_VERSION_DEBIAN=\"1.6.0~rc.1\"" )
    else()
        message( STATUS "test_version_cmake: git repository setup failed, skipping Git integration checks" )
    endif()
else()
    message( STATUS "test_version_cmake: git not found, skipping Git integration checks" )
endif()

file( REMOVE_RECURSE "${_tmp}" )

if( _failures GREATER 0 )
    message( FATAL_ERROR "test_version_cmake: ${_failures} of ${_checks} checks failed" )
endif()
message( STATUS "test_version_cmake: all ${_checks} checks passed" )
