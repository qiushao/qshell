cmake_minimum_required(VERSION 3.12)
project(qshell LANGUAGES CXX C)

message("CMAKE_SYSTEM_NAME = ${CMAKE_SYSTEM_NAME}")
message("CMAKE_BUILD_TYPE: ${CMAKE_BUILD_TYPE}")

if (CMAKE_SYSTEM_NAME MATCHES "Windows")
    message(STATUS "Qt6_DIR=$ENV{Qt6_DIR}")
    list(PREPEND CMAKE_PREFIX_PATH "$ENV{Qt6_DIR}")
    message(STATUS "CMAKE_PREFIX_PATH=${CMAKE_PREFIX_PATH}")
endif ()

if(NOT DEFINED APP_VERSION)
    set(APP_VERSION "1.0.0")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build vendored dependencies as static libraries" FORCE)

find_package(Qt6 COMPONENTS
        Core
        Concurrent
        Gui
        Widgets
        Network
        SerialPort
        Svg
        REQUIRED)

find_package(ZLIB QUIET)
if (ZLIB_FOUND)
    set(QSHELL_ZLIB_TARGET ZLIB::ZLIB)
else ()
    find_package(Qt6 COMPONENTS ZlibPrivate QUIET)
    if (TARGET Qt6::ZlibPrivate)
        set(QSHELL_ZLIB_TARGET Qt6::ZlibPrivate)
    endif ()
endif ()

# clang-tidy
option(QSLOG_CLANG_TIDY_ENABLE "run clang-tidy" ON)
if(QSLOG_CLANG_TIDY_ENABLE AND ${CMAKE_SYSTEM_NAME} STREQUAL "Linux")
    set(CMAKE_CXX_CLANG_TIDY "clang-tidy")
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
    message(STATUS "enabled clang-tidy")
endif()

add_subdirectory(third_party)
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Keep vendored libssh2 headers and libraries out of system packages.
    set_property(DIRECTORY third_party PROPERTY EXCLUDE_FROM_ALL ON)
endif ()
if (QSHELL_ZLIB_TARGET)
    add_compile_definitions(QSHELL_HAS_ZLIB)
endif ()
add_subdirectory(src)
if (UNIX)
    add_subdirectory(tools/qsession)
    add_dependencies(qshell qsession)
    target_include_directories(qshell PRIVATE tools/qsession)
endif ()
