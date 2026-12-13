cmake_minimum_required(VERSION 3.14.7 FATAL_ERROR)

list(APPEND CMAKE_MODULE_PATH
 "${PROJECT_SOURCE_DIR}/external/.cmake/"
)

include(ExternalLibraries)

## External Libs

# BioCore: in-tree biophysical core (normal tracked directory, not a submodule).
# Zero wxWidgets / OpenGL / FFmpeg dependencies.
add_subdirectory_with_folder("BioCore" BioCore)

# glm
add_subdirectory(glm)

# glew
if( WIN32 )
  add_subdirectory_with_folder("glew-cmake" glew-cmake)
elseif( UNIX )  
#  If wxWidgets is compiled with egl, glew also needs to be compiled with egl support.
  add_subdirectory(${PROJECT_SOURCE_DIR}/external/glew-cmake/build/cmake)
endif()

# ffmpeg
if( UNIX AND NOT EXISTS "${PROJECT_SOURCE_DIR}/external/ffmpeg/linux/.build/lib/libavcodec.a" )
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/external/ffmpeg)

# Configure external project
execute_process(
    COMMAND ${CMAKE_COMMAND} ${PROJECT_SOURCE_DIR}/external/ffmpeg
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/external/ffmpeg
)

#Build external project
execute_process(
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}/external/ffmpeg
)
endif()

if( WIN32 )
  set(ENV{FFMPEG_HOME} "${PROJECT_SOURCE_DIR}/external/ffmpeg/win32/")
elseif( UNIX )
  set(ENV{FFMPEG_HOME} "${PROJECT_SOURCE_DIR}/external/ffmpeg/linux/.build/")
  set(ENV{PKG_CONFIG_PATH} "${PROJECT_SOURCE_DIR}/external/ffmpeg/linux/.build/lib/pkgconfig")
endif()

find_package(FFmpeg
    COMPONENTS AVFORMAT AVCODEC SWRESAMPLE AVUTIL
    REQUIRED)

# openal-soft
option(ALSOFT_UTILS    "Build utility programs"             OFF)
option(ALSOFT_EXAMPLES "Build and install example programs" OFF)
if( MINGW )
    # MinGW links via libOpenAL32.dll.a; openal-soft's sed .def/.lib step fails under Ninja
    set( SED_EXECUTABLE "" CACHE FILEPATH "Disable sed .def/.lib generation on MinGW" FORCE )
endif()

add_subdirectory_with_folder("openal-soft" openal-soft)

# wxWidgets
set(wxUSE_OPENGL 1)
set(wxUSE_AUI 0)
set(wxUSE_PROPGRID 0)
set(wxUSE_QA 0)
set(wxUSE_RIBBON 0)
set(wxUSE_RICHTEXT 0)
set(wxUSE_WEBVIEW 0)
set(wxUSE_STC 0)
set(wxUSE_MEDIACTRL 0)
set(wxUSE_XRC 0)
set(wxUSE_XML 0)
set(wxUSE_WXHTML_HELP 0)
set(wxUSE_HTML 0)
set(wxUSE_DEBUGREPORT 0)
set(wxUSE_SOCKETS 0)
set(wxUSE_URL 0)
set(wxUSE_PROTOCOL_FTP 0)
set(wxUSE_PROTOCOL_HTTP 0)
set(wxUSE_GLCANVAS_EGL 0)

add_subdirectory_with_folder("wxWidgets" wxWidgets)

# google tests
if( WIN32 )
    set( gtest_force_shared_crt ON CACHE BOOL "Always use msvcrt.dll" FORCE)
endif()

enable_testing()
if( NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/googletest/CMakeLists.txt" )
    find_package( Git QUIET )
    if( GIT_FOUND AND EXISTS "${PROJECT_SOURCE_DIR}/.git" )
        message( STATUS "Initializing external/googletest submodule automatically..." )
        execute_process(
            COMMAND ${GIT_EXECUTABLE} submodule update --init -- external/googletest
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        )
    endif()
endif()
if( EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/googletest/CMakeLists.txt" )
    set( INSTALL_GTEST OFF CACHE BOOL "" FORCE )
    add_subdirectory_with_folder("googletest" googletest)
endif()
