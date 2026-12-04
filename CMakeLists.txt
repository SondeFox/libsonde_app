# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Clive Blackledge
# libsonde_app: SondeHub uploader core for receivers built on libsonde.
#
# Portable C++17 with a C++ API: no ESP-IDF headers, no exceptions, no RTTI,
# no allocation after construction. One file serves three kinds of build:
#   1. an ESP-IDF component: put this directory in EXTRA_COMPONENT_DIRS (the
#      component is named after the directory: keep the name "libsonde_app");
#   2. a standalone host build:  cmake -S . -B build && cmake --build build;
#   3. add_subdirectory() from a parent project.
#
# It needs a checkout of libsonde for one header it compiles against
# (src/amateur_packets.h, the Horus v3 / openSTRATOkit packet codec the
# decoder uses too), for include/sonde.h, whose API version the configure
# step reads, and, for the host tests, its test harness. It is looked for
#   - where -DLIBSONDE_DIR=... (or the environment variable) says, else
#   - beside this directory, in ../libsonde.
# A relative -DLIBSONDE_DIR is taken from the directory cmake was run in; a
# relative value in the environment from this directory. libsonde need not be
# built or linked.

set(SONDE_APP_SOURCES
    src/geo.cpp
    src/crc32.cpp
    src/nmea.cpp
    src/sondehub.cpp
    src/sondehub_format.cpp
    src/sondehub_http.cpp
    src/sondehub_queue.cpp
    src/improbability.cpp
    src/listener.cpp
    src/gzip.cpp
)

# The libsonde this version goes with: major.minor of SONDE_API_VERSION in
# its include/sonde.h (CHANGELOG.md names the release). Two headers of
# libsonde are compiled into this library and its tests, so the pair matters.
set(SONDE_APP_LIBSONDE_API "0.4")

macro(sonde_app_find_libsonde)
    if(NOT LIBSONDE_DIR AND DEFINED ENV{LIBSONDE_DIR})
        set(LIBSONDE_DIR "$ENV{LIBSONDE_DIR}")
    endif()
    if(LIBSONDE_DIR)
        # Remembered in the cache: a later re-configure need not have the
        # environment variable again.
        set(LIBSONDE_DIR "${LIBSONDE_DIR}" CACHE PATH "libsonde checkout (default: ../libsonde)")
    else()
        set(LIBSONDE_DIR "${CMAKE_CURRENT_LIST_DIR}/../libsonde")
    endif()
    get_filename_component(LIBSONDE_DIR "${LIBSONDE_DIR}" ABSOLUTE
                           BASE_DIR "${CMAKE_CURRENT_LIST_DIR}")
    if(NOT EXISTS "${LIBSONDE_DIR}/src/amateur_packets.h")
        message(FATAL_ERROR
            "libsonde_app needs a libsonde checkout: none at ${LIBSONDE_DIR}. "
            "Put one beside this directory or pass -DLIBSONDE_DIR=/path/to/libsonde.")
    endif()
    set(_sonde_api_found "unknown")
    if(EXISTS "${LIBSONDE_DIR}/include/sonde.h")
        file(STRINGS "${LIBSONDE_DIR}/include/sonde.h" _sonde_api_major
             REGEX "^#define SONDE_API_VERSION_MAJOR[ \t]+[0-9]+")
        file(STRINGS "${LIBSONDE_DIR}/include/sonde.h" _sonde_api_minor
             REGEX "^#define SONDE_API_VERSION_MINOR[ \t]+[0-9]+")
        string(REGEX REPLACE "[^0-9]*([0-9]+).*" "\\1" _sonde_api_major "${_sonde_api_major}")
        string(REGEX REPLACE "[^0-9]*([0-9]+).*" "\\1" _sonde_api_minor "${_sonde_api_minor}")
        set(_sonde_api_found "${_sonde_api_major}.${_sonde_api_minor}")
    endif()
    if(NOT _sonde_api_found STREQUAL SONDE_APP_LIBSONDE_API)
        set(_sonde_api_text
            "libsonde_app goes with libsonde ${SONDE_APP_LIBSONDE_API}.x. The checkout at "
            "${LIBSONDE_DIR} is ${_sonde_api_found}. ")
        if(SONDE_APP_ALLOW_LIBSONDE_MISMATCH)
            message(WARNING ${_sonde_api_text}
                "SONDE_APP_ALLOW_LIBSONDE_MISMATCH is set: continuing with this pair.")
        else()
            message(FATAL_ERROR ${_sonde_api_text}
                "Use two versions that were released together (CHANGELOG.md), or pass "
                "-DSONDE_APP_ALLOW_LIBSONDE_MISMATCH=ON to try this pair at your own risk.")
        endif()
    endif()
endmacro()

# ---------------------------------------------------------------------------
# 1. ESP-IDF component.
if(ESP_PLATFORM)
    # ESP-IDF first reads every component in a separate `cmake -P` run that
    # only collects requirements and sees neither the cache nor -D values:
    # nothing is looked up or checked there.
    if(CMAKE_BUILD_EARLY_EXPANSION)
        set(LIBSONDE_DIR "${CMAKE_CURRENT_LIST_DIR}/../libsonde")
    else()
        sonde_app_find_libsonde()
    endif()
    idf_component_register(SRCS ${SONDE_APP_SOURCES}
                           INCLUDE_DIRS include
                           PRIV_INCLUDE_DIRS "${LIBSONDE_DIR}/src")
    target_compile_options(${COMPONENT_LIB} PRIVATE -fno-exceptions -fno-rtti)
    return()
endif()

# ---------------------------------------------------------------------------
# 2. / 3. Host build.
cmake_minimum_required(VERSION 3.16)
sonde_app_find_libsonde()

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(libsonde_app LANGUAGES CXX VERSION 0.1.0)
    set(SONDE_APP_TOP_LEVEL ON)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
    endif()
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
else()
    set(SONDE_APP_TOP_LEVEL OFF)
endif()

option(SONDE_APP_BUILD_TESTS "Build the libsonde_app unit tests" ${SONDE_APP_TOP_LEVEL})
option(SONDE_APP_SANITIZE "Build libsonde_app and its tests with ASan/UBSan" OFF)
option(SONDE_APP_REQUIRE_ZLIB "Fail when the system zlib (used by one test) is missing" OFF)

add_library(sonde_app STATIC ${SONDE_APP_SOURCES})
add_library(sonde::app ALIAS sonde_app)
target_include_directories(sonde_app
    PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE "${LIBSONDE_DIR}/src")
target_compile_features(sonde_app PUBLIC cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    # The device build has no exceptions/RTTI; keep the host honest.
    target_compile_options(sonde_app PRIVATE -fno-exceptions -fno-rtti -Wall -Wextra)
endif()

if(SONDE_APP_SANITIZE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    # float-cast-overflow is named because GCC's "undefined" group leaves it
    # out (Clang's has it).
    set(_sonde_app_san -fsanitize=address,undefined,float-cast-overflow
                       -fno-omit-frame-pointer -fno-sanitize-recover=all)
    target_compile_options(sonde_app PUBLIC ${_sonde_app_san})
    target_link_options(sonde_app PUBLIC ${_sonde_app_san})
endif()

if(NOT SONDE_APP_BUILD_TESTS)
    return()
endif()

# The glue between libsonde's telemetry and this library's Frame, as the
# guide shows it: compiled here so that it keeps building against both
# headers. Nothing links it.
add_library(example_feed_from_libsonde OBJECT examples/feed_from_libsonde.cpp)
target_link_libraries(example_feed_from_libsonde PRIVATE sonde_app)
target_include_directories(example_feed_from_libsonde PRIVATE "${LIBSONDE_DIR}/include")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(example_feed_from_libsonde PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# Host tests. They use libsonde's header-only test harness and replay golden
# vectors exported from the SondeFox apps' Kotlin (testdata/golden), which are
# unpacked into the build tree at test time (Python 3).
enable_testing()
if(NOT EXISTS "${LIBSONDE_DIR}/tests/test_harness.h")
    message(FATAL_ERROR "the tests need ${LIBSONDE_DIR}/tests/test_harness.h")
endif()
find_package(Python3 COMPONENTS Interpreter REQUIRED)
if(SONDE_APP_REQUIRE_ZLIB)
    find_package(ZLIB REQUIRED)
else()
    find_package(ZLIB QUIET)
endif()

set(SONDE_APP_GOLDEN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/testdata/golden")

function(sonde_app_test name)
    add_executable(test_app_${name} tests/test_${name}.cpp)
    target_link_libraries(test_app_${name} PRIVATE sonde_app)
    target_include_directories(test_app_${name} PRIVATE "${LIBSONDE_DIR}/tests")
    target_compile_definitions(test_app_${name} PRIVATE
        SONDE_GOLDEN_DIR="${SONDE_APP_GOLDEN_DIR}")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(test_app_${name} PRIVATE -Wall -Wextra -fno-rtti)
    endif()
endfunction()

# Geodesy and the NMEA parser.
foreach(t geo nmea)
    sonde_app_test(${t})
    add_test(NAME app_${t} COMMAND test_app_${t})
endforeach()

# The SondeHub upload core against the Kotlin's vectors.
set(_sh_golden "${SONDE_APP_GOLDEN_DIR}/sondehub")
set(_sh_vec_dir "${CMAKE_CURRENT_BINARY_DIR}/sondehub_vectors")
file(MAKE_DIRECTORY "${_sh_vec_dir}")
foreach(v format payload gates drive response sync listener amateur sync_amateur)
    add_test(NAME app_sondehub_unpack_${v}
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/gunzip.py
                     "${_sh_golden}/${v}.tsv.gz" "${_sh_vec_dir}/${v}.tsv")
    set_tests_properties(app_sondehub_unpack_${v} PROPERTIES FIXTURES_SETUP sondehub_vectors)
endforeach()
foreach(t sondehub_format sondehub_payload sondehub_response sondehub_sync improbability listener)
    sonde_app_test(${t})
    add_test(NAME app_${t} COMMAND test_app_${t} "${_sh_vec_dir}")
    set_tests_properties(app_${t} PROPERTIES FIXTURES_REQUIRED sondehub_vectors)
endforeach()

# An independent check in Python (standard library only, no code shared with
# the C++): every payload the builder produced from the vectors is dumped and
# validated as a SondeHub document, and so are the vectors' own requests.
add_test(NAME app_sondehub_payload_dump
         COMMAND test_app_sondehub_payload "${_sh_vec_dir}" "${_sh_vec_dir}/cpp_payloads.jsonl")
set_tests_properties(app_sondehub_payload_dump PROPERTIES
                     FIXTURES_REQUIRED sondehub_vectors FIXTURES_SETUP sondehub_dump)
add_test(NAME app_sondehub_check
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/sondehub_check.py
                 --vectors "${_sh_vec_dir}" --jsonl "${_sh_vec_dir}/cpp_payloads.jsonl")
set_tests_properties(app_sondehub_check PROPERTIES
                     FIXTURES_REQUIRED "sondehub_vectors;sondehub_dump")

# gzip writer and the whole-pipeline fuzz. The system zlib, when CMake finds
# it, stands in for a device's deflater in the host tests; the library does
# not link it.
foreach(t gzip sondehub_fuzz)
    sonde_app_test(${t})
endforeach()
if(ZLIB_FOUND)
    target_link_libraries(test_app_gzip PRIVATE ZLIB::ZLIB)
    target_compile_definitions(test_app_gzip PRIVATE SONDE_HAVE_ZLIB=1)
else()
    target_compile_definitions(test_app_gzip PRIVATE SONDE_HAVE_ZLIB=0)
endif()
set(_sh_gz_dir "${CMAKE_CURRENT_BINARY_DIR}/sondehub_gzip")
file(MAKE_DIRECTORY "${_sh_gz_dir}")
add_test(NAME app_gzip COMMAND test_app_gzip "${_sh_gz_dir}")
add_test(NAME app_sondehub_fuzz COMMAND test_app_sondehub_fuzz)
if(ZLIB_FOUND)
    # Python's own gunzip must give back the document the writer compressed.
    set_tests_properties(app_gzip PROPERTIES FIXTURES_SETUP sondehub_gz)
    add_test(NAME app_gzip_python
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/sondehub_check.py
                     --gunzip "${_sh_gz_dir}/bundle_zlib.gz" "${_sh_gz_dir}/bundle_stored.gz"
                     --expect "${_sh_gz_dir}/bundle.json")
    set_tests_properties(app_gzip_python PROPERTIES FIXTURES_REQUIRED sondehub_gz)
endif()

# The upload core over real sockets: tools/sondehub_host_driver.cpp sends what
# a device would send (queue, gzip, listener, plain HTTP) to the stand-in
# server tools/sondehub_mock.py, on loopback only. Nothing here can reach
# SondeHub: the base-URL policy refuses plain HTTP to any other host.
if(UNIX)
    add_executable(sondehub_host_driver tools/sondehub_host_driver.cpp)
    target_link_libraries(sondehub_host_driver PRIVATE sonde_app)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(sondehub_host_driver PRIVATE -Wall -Wextra -fno-rtti)
    endif()
    if(ZLIB_FOUND)
        target_link_libraries(sondehub_host_driver PRIVATE ZLIB::ZLIB)
        target_compile_definitions(sondehub_host_driver PRIVATE SONDE_HAVE_ZLIB=1)
        target_include_directories(sondehub_host_driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    endif()
    add_test(NAME app_sondehub_mock
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/sondehub_mock_selftest.py
                     --driver $<TARGET_FILE:sondehub_host_driver>
                     --workdir "${CMAKE_CURRENT_BINARY_DIR}/sondehub_mock"
                     --vectors "${_sh_vec_dir}/sync.tsv")
    set_tests_properties(app_sondehub_mock PROPERTIES TIMEOUT 120
                         FIXTURES_REQUIRED sondehub_vectors)
endif()
