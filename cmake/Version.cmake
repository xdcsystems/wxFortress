# wxFortress version resolution (single source of truth).
#
# Compatible with cmake_minimum_required( VERSION 3.14.7 ) and with script mode (cmake -P):
# nothing here relies on CMAKE_SOURCE_DIR, WIN32, file( CONFIGURE ) or cmake_path().
#
# Priority:
#   1. WXFORTRESS_VERSION_OVERRIDE ("1.5.0", "v1.5.0-rc.1", ...): bypasses Git entirely.
#   2. Git: git describe --tags --long --match "v*" (v1.2.3, v1.2.3-rc.1 and legacy v.1.0.1 tags).
#      Without a reachable tag (shallow clone) the base version comes from the root VERSION file
#      and the commit hash from git rev-parse.
#   3. Root VERSION file (tarball / no .git / no git executable).
#
# VERSION file invariant: VERSION always holds the *latest released* MAJOR.MINOR.PATCH and is
# updated in the release commit that gets tagged vX.Y.Z. Shallow-clone Debian versions
# X.Y.Z+git0.<sha> then sort above X.Y.Z and never block apt upgrades to the next release.
#
# Every numeric component must match (0|[1-9][0-9]{0,8}): no leading zeros (08 is an invalid
# octal literal in C++ and .rc files) and at most 9 digits (fits a 32-bit int). CMake 3.14 regexes
# have no {m,n} quantifier, so the digit count is checked separately.
#
# wxfortress_format_version() sets in the caller's scope:
#   WXFORTRESS_VERSION_MAJOR / MINOR / PATCH / TWEAK (TWEAK = commits since the tag)
#   WXFORTRESS_VERSION_PRERELEASE  ("rc.1", "alpha-1" or empty)
#   WXFORTRESS_VERSION_IS_RELEASE  (1 for a clean release tag, tarball or plain override)
#   WXFORTRESS_VERSION_IS_DIRTY    (1 when tracked files are modified)
#   WXFORTRESS_VERSION_IS_SHALLOW  (1 when Git found no tag and VERSION was used)
#   WXFORTRESS_VERSION_SOURCE      (override, git, shallow or tarball)
#   WXFORTRESS_GIT_HASH            (short hash, "override" or "unknown")
#   WXFORTRESS_VERSION_STRING      (e.g. "1.5.0", "1.4.0+8 (95eecd6)", "1.4.0-dev (95eecd6)")
#   WXFORTRESS_VERSION_WINDOW_TITLE ("wxFortress " + WXFORTRESS_VERSION_STRING)
#   WXFORTRESS_VERSION_DEBIAN      (native Debian version, e.g. "1.5.0~rc.1+git3.95eecd6")
#   WXFORTRESS_VERSION_NUMERIC     ("MAJOR.MINOR.PATCH.TWEAK")
#   WXFORTRESS_RC_MAJOR / MINOR / PATCH / TWEAK (clamped to 65535 for VS_VERSION_INFO)
#   WXFORTRESS_RC_FILEFLAGS        (0x0L or VS_FF_PRERELEASE)

set( _WXFORTRESS_VERSION_NUM "(0|[1-9][0-9]*)" )
set( _WXFORTRESS_VERSION_PRE "[0-9A-Za-z.-]+" )

# Sets <out_var> to TRUE when every given numeric component has at most 9 digits.
function( _wxfortress_version_digits_ok out_var )
    set( _ok TRUE )
    foreach( _component IN LISTS ARGN )
        string( LENGTH "${_component}" _len )
        if( _len GREATER 9 )
            set( _ok FALSE )
        endif()
    endforeach()
    set( ${out_var} ${_ok} PARENT_SCOPE )
endfunction()

# Pure parser / formatter: no execute_process, no file I/O.
#   BASE_VERSION      contents of the root VERSION file ("1.4.0"), used when Git has no tag
#   DESCRIBE_OUTPUT   output of git describe --tags --long --match "v*" (empty when it failed)
#   REV_PARSE_OUTPUT  output of git rev-parse --short=7 HEAD (empty when it failed)
#   VERSION_OVERRIDE  explicit version; wins over everything else (empty = none)
#   IS_DIRTY          1 when the working tree has modified tracked files
function( wxfortress_format_version )
    cmake_parse_arguments( PARSE_ARGV 0 _wfv ""
        "BASE_VERSION;DESCRIBE_OUTPUT;REV_PARSE_OUTPUT;VERSION_OVERRIDE;IS_DIRTY" "" )
    if( _wfv_UNPARSED_ARGUMENTS )
        message( FATAL_ERROR "wxfortress_format_version: unexpected arguments: ${_wfv_UNPARSED_ARGUMENTS}" )
    endif()

    set( _num "${_WXFORTRESS_VERSION_NUM}" )
    set( _pre_re "${_WXFORTRESS_VERSION_PRE}" )

    set( _major 0 )
    set( _minor 0 )
    set( _patch 0 )
    set( _tweak 0 )
    set( _pre "" )
    set( _hash "unknown" )
    set( _is_release 1 )
    set( _is_dirty 0 )
    set( _is_shallow 0 )
    set( _source "" )

    set( _dirty_requested 0 )
    if( _wfv_IS_DIRTY )
        set( _dirty_requested 1 )
    endif()

    if( NOT "${_wfv_VERSION_OVERRIDE}" STREQUAL "" )
        set( _ok FALSE )
        if( "${_wfv_VERSION_OVERRIDE}" MATCHES "^v?${_num}\\.${_num}\\.${_num}(-(${_pre_re}))?$" )
            set( _major "${CMAKE_MATCH_1}" )
            set( _minor "${CMAKE_MATCH_2}" )
            set( _patch "${CMAKE_MATCH_3}" )
            set( _pre "${CMAKE_MATCH_5}" )
            _wxfortress_version_digits_ok( _ok "${_major}" "${_minor}" "${_patch}" )
        endif()
        if( NOT _ok )
            message( FATAL_ERROR
                "Invalid WXFORTRESS_VERSION_OVERRIDE '${_wfv_VERSION_OVERRIDE}': expected "
                "[v]MAJOR.MINOR.PATCH[-PRERELEASE] with numeric parts 0..999999999 without leading zeros "
                "and PRERELEASE made of [0-9A-Za-z.-]" )
        endif()
        set( _hash "override" )
        set( _source "override" )
        if( NOT "${_pre}" STREQUAL "" )
            set( _is_release 0 )
        endif()
    else()
        set( _describe_ok FALSE )
        set( _describe "${_wfv_DESCRIBE_OUTPUT}" )
        string( STRIP "${_describe}" _describe )
        if( NOT "${_describe}" STREQUAL "" )
            if( "${_describe}" MATCHES "^v\\.?${_num}\\.${_num}\\.${_num}(-(${_pre_re}))?-${_num}-g([0-9a-fA-F]+)$" )
                set( _major "${CMAKE_MATCH_1}" )
                set( _minor "${CMAKE_MATCH_2}" )
                set( _patch "${CMAKE_MATCH_3}" )
                set( _pre "${CMAKE_MATCH_5}" )
                set( _tweak "${CMAKE_MATCH_6}" )
                string( TOLOWER "${CMAKE_MATCH_7}" _hash )
                _wxfortress_version_digits_ok( _describe_ok "${_major}" "${_minor}" "${_patch}" "${_tweak}" )
            endif()
            if( NOT _describe_ok )
                message( WARNING "wxFortress: ignoring unrecognised git describe output '${_describe}'" )
                set( _pre "" )
                set( _tweak 0 )
                set( _hash "unknown" )
            endif()
        endif()

        if( _describe_ok )
            set( _source "git" )
            set( _is_dirty ${_dirty_requested} )
            if( _tweak GREATER 0 OR NOT "${_pre}" STREQUAL "" )
                set( _is_release 0 )
            endif()
        else()
            set( _base "${_wfv_BASE_VERSION}" )
            string( STRIP "${_base}" _base )
            set( _ok FALSE )
            if( "${_base}" MATCHES "^${_num}\\.${_num}\\.${_num}$" )
                set( _major "${CMAKE_MATCH_1}" )
                set( _minor "${CMAKE_MATCH_2}" )
                set( _patch "${CMAKE_MATCH_3}" )
                _wxfortress_version_digits_ok( _ok "${_major}" "${_minor}" "${_patch}" )
            endif()
            if( NOT _ok )
                message( FATAL_ERROR
                    "wxFortress: Git provides no version tag and the VERSION file content '${_base}' is not "
                    "MAJOR.MINOR.PATCH (numeric parts 0..999999999 without leading zeros)" )
            endif()

            set( _rev "${_wfv_REV_PARSE_OUTPUT}" )
            string( STRIP "${_rev}" _rev )
            if( "${_rev}" MATCHES "^[0-9a-fA-F]+$" )
                string( TOLOWER "${_rev}" _hash )
                set( _source "shallow" )
                set( _is_shallow 1 )
                set( _is_release 0 )
                set( _is_dirty ${_dirty_requested} )
            else()
                set( _source "tarball" )
                set( _hash "unknown" )
            endif()
        endif()
    endif()

    set( _core "${_major}.${_minor}.${_patch}" )
    set( _base_string "${_core}" )
    set( _debian "${_core}" )
    if( NOT "${_pre}" STREQUAL "" )
        set( _base_string "${_core}-${_pre}" )
        string( REPLACE "-" "." _pre_debian "${_pre}" )
        set( _debian "${_core}~${_pre_debian}" )
    endif()

    set( _dirty_suffix "" )
    if( _is_dirty )
        set( _dirty_suffix "-dirty" )
    endif()

    if( _source STREQUAL "shallow" )
        set( _string "${_core}-dev (${_hash}${_dirty_suffix})" )
        set( _debian "${_debian}+git0.${_hash}" )
    elseif( _tweak GREATER 0 )
        set( _string "${_base_string}+${_tweak} (${_hash}${_dirty_suffix})" )
        set( _debian "${_debian}+git${_tweak}.${_hash}" )
    else()
        set( _string "${_base_string}" )
        if( _is_dirty )
            set( _string "${_string} (dirty)" )
        endif()
    endif()
    if( _is_dirty )
        set( _debian "${_debian}+dirty" )
    endif()

    set( _rc_fileflags "VS_FF_PRERELEASE" )
    if( _is_release AND NOT _is_dirty )
        set( _rc_fileflags "0x0L" )
    endif()

    foreach( _part major minor patch tweak )
        string( TOUPPER "${_part}" _upper )
        set( _rc "${_${_part}}" )
        if( _rc GREATER 65535 )
            set( _rc 65535 )
        endif()
        set( WXFORTRESS_RC_${_upper} "${_rc}" PARENT_SCOPE )
        set( WXFORTRESS_VERSION_${_upper} "${_${_part}}" PARENT_SCOPE )
    endforeach()

    set( WXFORTRESS_VERSION_PRERELEASE "${_pre}" PARENT_SCOPE )
    set( WXFORTRESS_VERSION_IS_RELEASE "${_is_release}" PARENT_SCOPE )
    set( WXFORTRESS_VERSION_IS_DIRTY "${_is_dirty}" PARENT_SCOPE )
    set( WXFORTRESS_VERSION_IS_SHALLOW "${_is_shallow}" PARENT_SCOPE )
    set( WXFORTRESS_VERSION_SOURCE "${_source}" PARENT_SCOPE )
    set( WXFORTRESS_GIT_HASH "${_hash}" PARENT_SCOPE )
    set( WXFORTRESS_VERSION_STRING "${_string}" PARENT_SCOPE )
    set( WXFORTRESS_VERSION_WINDOW_TITLE "wxFortress ${_string}" PARENT_SCOPE )
    set( WXFORTRESS_VERSION_DEBIAN "${_debian}" PARENT_SCOPE )
    set( WXFORTRESS_VERSION_NUMERIC "${_major}.${_minor}.${_patch}.${_tweak}" PARENT_SCOPE )
    set( WXFORTRESS_RC_FILEFLAGS "${_rc_fileflags}" PARENT_SCOPE )
endfunction()

# I/O wrapper: reads ${SOURCE_DIR}/VERSION, runs git when available and delegates all parsing and
# formatting to wxfortress_format_version(). Also sets WXFORTRESS_GIT_EXECUTABLE (the git used, or
# empty) in the caller's scope.
#   SOURCE_DIR        repository root
#   GIT_EXECUTABLE    git to use; searched for (with Windows install hints) when missing
#   VERSION_OVERRIDE  explicit version (empty = none)
#   DIRTY_CHECK       append a dirty marker when tracked files are modified
function( wxfortress_resolve_version )
    cmake_parse_arguments( PARSE_ARGV 0 _wrv ""
        "SOURCE_DIR;GIT_EXECUTABLE;VERSION_OVERRIDE;DIRTY_CHECK" "" )
    if( _wrv_UNPARSED_ARGUMENTS )
        message( FATAL_ERROR "wxfortress_resolve_version: unexpected arguments: ${_wrv_UNPARSED_ARGUMENTS}" )
    endif()
    if( "${_wrv_SOURCE_DIR}" STREQUAL "" )
        message( FATAL_ERROR "wxfortress_resolve_version: SOURCE_DIR is required" )
    endif()
    set( _src "${_wrv_SOURCE_DIR}" )

    set( _base "" )
    if( EXISTS "${_src}/VERSION" )
        file( READ "${_src}/VERSION" _base )
        string( STRIP "${_base}" _base )
    endif()

    set( _describe "" )
    set( _rev "" )
    set( _dirty 0 )
    set( _git "" )

    if( "${_wrv_VERSION_OVERRIDE}" STREQUAL "" AND EXISTS "${_src}/.git" )
        if( _wrv_GIT_EXECUTABLE AND EXISTS "${_wrv_GIT_EXECUTABLE}" )
            set( _git "${_wrv_GIT_EXECUTABLE}" )
        else()
            set( _hints "" )
            if( CMAKE_HOST_WIN32 )
                if( NOT "$ENV{ProgramFiles}" STREQUAL "" )
                    file( TO_CMAKE_PATH "$ENV{ProgramFiles}/Git/cmd" _hint )
                    list( APPEND _hints "${_hint}" )
                endif()
                # $ENV{ProgramFiles(x86)} is a syntax error under CMP0053=NEW: read it indirectly.
                set( _pf86_env "ProgramFiles(x86)" )
                set( _pf86 "$ENV{${_pf86_env}}" )
                if( NOT "${_pf86}" STREQUAL "" )
                    file( TO_CMAKE_PATH "${_pf86}/Git/cmd" _hint )
                    list( APPEND _hints "${_hint}" )
                endif()
                if( NOT "$ENV{LOCALAPPDATA}" STREQUAL "" )
                    file( TO_CMAKE_PATH "$ENV{LOCALAPPDATA}/Programs/Git/cmd" _hint )
                    list( APPEND _hints "${_hint}" )
                endif()
            endif()
            find_program( WXFORTRESS_GIT_PROGRAM NAMES git HINTS ${_hints} )
            if( WXFORTRESS_GIT_PROGRAM AND EXISTS "${WXFORTRESS_GIT_PROGRAM}" )
                set( _git "${WXFORTRESS_GIT_PROGRAM}" )
            endif()
        endif()

        if( _git )
            execute_process(
                COMMAND "${_git}" describe --tags --long --match "v*" --abbrev=7
                WORKING_DIRECTORY "${_src}"
                RESULT_VARIABLE _git_desc_rc
                OUTPUT_VARIABLE _git_desc_out
                ERROR_QUIET
                OUTPUT_STRIP_TRAILING_WHITESPACE
            )
            set( _git_ok FALSE )
            if( _git_desc_rc EQUAL 0 )
                set( _describe "${_git_desc_out}" )
                set( _git_ok TRUE )
            else()
                execute_process(
                    COMMAND "${_git}" rev-parse --short=7 HEAD
                    WORKING_DIRECTORY "${_src}"
                    RESULT_VARIABLE _git_rev_rc
                    OUTPUT_VARIABLE _git_rev_out
                    ERROR_QUIET
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                )
                if( _git_rev_rc EQUAL 0 )
                    set( _rev "${_git_rev_out}" )
                    set( _git_ok TRUE )
                endif()
            endif()

            if( _git_ok AND _wrv_DIRTY_CHECK )
                execute_process(
                    COMMAND "${_git}" status --porcelain --untracked-files=no --ignore-submodules=dirty
                    WORKING_DIRECTORY "${_src}"
                    RESULT_VARIABLE _git_status_rc
                    OUTPUT_VARIABLE _git_status_out
                    ERROR_QUIET
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                )
                if( _git_status_rc EQUAL 0 AND NOT "${_git_status_out}" STREQUAL "" )
                    set( _dirty 1 )
                elseif( NOT _git_status_rc EQUAL 0 )
                    message( WARNING "wxFortress: git status failed (${_git_status_rc}); assuming a clean tree" )
                endif()
            endif()
        endif()
    endif()

    wxfortress_format_version(
        BASE_VERSION "${_base}"
        DESCRIBE_OUTPUT "${_describe}"
        REV_PARSE_OUTPUT "${_rev}"
        VERSION_OVERRIDE "${_wrv_VERSION_OVERRIDE}"
        IS_DIRTY "${_dirty}"
    )

    foreach( _var
        WXFORTRESS_VERSION_MAJOR WXFORTRESS_VERSION_MINOR WXFORTRESS_VERSION_PATCH WXFORTRESS_VERSION_TWEAK
        WXFORTRESS_VERSION_PRERELEASE WXFORTRESS_VERSION_IS_RELEASE WXFORTRESS_VERSION_IS_DIRTY
        WXFORTRESS_VERSION_IS_SHALLOW WXFORTRESS_VERSION_SOURCE WXFORTRESS_GIT_HASH
        WXFORTRESS_VERSION_STRING WXFORTRESS_VERSION_WINDOW_TITLE WXFORTRESS_VERSION_DEBIAN
        WXFORTRESS_VERSION_NUMERIC WXFORTRESS_RC_MAJOR WXFORTRESS_RC_MINOR WXFORTRESS_RC_PATCH
        WXFORTRESS_RC_TWEAK WXFORTRESS_RC_FILEFLAGS )
        set( ${_var} "${${_var}}" PARENT_SCOPE )
    endforeach()
    set( WXFORTRESS_GIT_EXECUTABLE "${_git}" PARENT_SCOPE )
endfunction()

# Writes the generated version files from the variables set by wxfortress_resolve_version().
# configure_file() leaves a file (and its mtime) untouched when its content does not change.
#   SOURCE_DIR   repository root (templates)
#   BINARY_DIR   build directory (outputs)
#   GENERATE_RC  also write generated/wxFortress.rc (Windows)
function( wxfortress_write_version_files )
    cmake_parse_arguments( PARSE_ARGV 0 _wvf "" "SOURCE_DIR;BINARY_DIR;GENERATE_RC" "" )
    if( "${_wvf_SOURCE_DIR}" STREQUAL "" OR "${_wvf_BINARY_DIR}" STREQUAL "" )
        message( FATAL_ERROR "wxfortress_write_version_files: SOURCE_DIR and BINARY_DIR are required" )
    endif()
    configure_file(
        "${_wvf_SOURCE_DIR}/src/Common/Version.cpp.in"
        "${_wvf_BINARY_DIR}/generated/Common/Version.cpp"
        @ONLY NEWLINE_STYLE LF
    )
    configure_file(
        "${_wvf_SOURCE_DIR}/cmake/wxFortress_version.txt.in"
        "${_wvf_BINARY_DIR}/wxFortress_version.txt"
        @ONLY NEWLINE_STYLE LF
    )
    if( _wvf_GENERATE_RC )
        configure_file(
            "${_wvf_SOURCE_DIR}/resources/wxFortress.rc.in"
            "${_wvf_BINARY_DIR}/generated/wxFortress.rc"
            @ONLY NEWLINE_STYLE LF
        )
    endif()
endfunction()
