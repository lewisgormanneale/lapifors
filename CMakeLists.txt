cmake_minimum_required(VERSION 3.24)

project(Lapifors
    VERSION 0.1.0
    DESCRIPTION "Native cross-platform reimplementation of the Harry Potter and the Prisoner of Azkaban PC engine"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

add_library(lapifors_warnings INTERFACE)
if(MSVC)
    target_compile_options(lapifors_warnings INTERFACE /W4 /permissive- /utf-8)
else()
    target_compile_options(lapifors_warnings INTERFACE -Wall -Wextra -Wpedantic)
endif()

configure_file(src/app/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/lapifors/version.h @ONLY)

add_executable(lapifors src/app/main.cpp)
target_include_directories(lapifors PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(lapifors PRIVATE lapifors_warnings)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
