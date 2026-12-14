# Build-time version generation, run on every build by the wxFortress_version target:
#   cmake -DWXFORTRESS_SOURCE_DIR=... -DWXFORTRESS_BINARY_DIR=... -DWXFORTRESS_GENERATE_RC=0|1
#         -DGIT_EXECUTABLE=... -DWXFORTRESS_VERSION_OVERRIDE=... -DWXFORTRESS_VERSION_DIRTY_CHECK=ON|OFF
#         -P cmake/GenerateVersion.cmake
# Outputs whose content is unchanged keep their mtime, so an unchanged version recompiles nothing.
cmake_minimum_required( VERSION 3.14.7 )

foreach( _required WXFORTRESS_SOURCE_DIR WXFORTRESS_BINARY_DIR )
    if( "${${_required}}" STREQUAL "" )
        message( FATAL_ERROR "GenerateVersion.cmake: -D${_required}=... is required" )
    endif()
endforeach()

include( "${CMAKE_CURRENT_LIST_DIR}/Version.cmake" )

wxfortress_resolve_version(
    SOURCE_DIR "${WXFORTRESS_SOURCE_DIR}"
    GIT_EXECUTABLE "${GIT_EXECUTABLE}"
    VERSION_OVERRIDE "${WXFORTRESS_VERSION_OVERRIDE}"
    DIRTY_CHECK "${WXFORTRESS_VERSION_DIRTY_CHECK}"
)

wxfortress_write_version_files(
    SOURCE_DIR "${WXFORTRESS_SOURCE_DIR}"
    BINARY_DIR "${WXFORTRESS_BINARY_DIR}"
    GENERATE_RC "${WXFORTRESS_GENERATE_RC}"
)

message( STATUS "wxFortress version: ${WXFORTRESS_VERSION_STRING} (Debian: ${WXFORTRESS_VERSION_DEBIAN})" )
