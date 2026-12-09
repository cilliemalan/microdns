cmake_minimum_required(VERSION 3.30)

project(microdns VERSION 3.0.0 LANGUAGES C CXX)

option(MICRODNS_STATIC "Link executables fully statically" OFF)
option(MICRODNS_WERROR "Treat compiler warnings as errors" OFF)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Put all binaries in the root of the build directory.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

add_library(microdns_warnings INTERFACE)
target_compile_options(microdns_warnings INTERFACE -Wall -Wextra -Wpedantic)
if(MICRODNS_WERROR)
    target_compile_options(microdns_warnings INTERFACE -Werror)
endif()

if(MICRODNS_STATIC)
    add_link_options(-static)
endif()

include(cmake/Dependencies.cmake)

add_subdirectory(lib)
add_subdirectory(src)
add_subdirectory(test)
