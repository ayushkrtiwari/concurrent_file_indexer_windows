cmake_minimum_required(VERSION 3.16)
project(ConcurrentFileIndexerWindows VERSION 1.0.0 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "ConcurrentFileIndexerWindows requires Windows (Win32 IOCP / SRWLOCK).")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(WININDEX_BUILD_TESTS "Build Win32 indexer tests" ON)

add_library(winindex_core STATIC
    src/file_index.cpp
    src/iocp_indexer.cpp
)

target_include_directories(winindex_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_definitions(winindex_core
    PUBLIC
        UNICODE
        _UNICODE
        _WIN32_WINNT=0x0A00
        WINVER=0x0A00
        NOMINMAX
        WIN32_LEAN_AND_MEAN
)

if(MSVC)
    target_compile_options(winindex_core PUBLIC /W4 /permissive- /Zc:__cplusplus $<$<CONFIG:Release>:/O2>)
else()
    target_compile_options(winindex_core PUBLIC -Wall -Wextra -Wpedantic $<$<CONFIG:Release>:-O3 -march=native>)
endif()

add_executable(winindex src/main.cpp)
target_link_libraries(winindex PRIVATE winindex_core shell32)

include(CheckIPOSupported)
check_ipo_supported(RESULT winindex_ipo_supported OUTPUT winindex_ipo_error)
if(winindex_ipo_supported)
    set_property(TARGET winindex_core PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    set_property(TARGET winindex PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()

if(WININDEX_BUILD_TESTS)
    enable_testing()
    add_executable(winindex_tests tests/test_indexer.cpp)
    target_link_libraries(winindex_tests PRIVATE winindex_core)
    add_test(NAME ConcurrentFileIndexerTests COMMAND winindex_tests)
endif()
