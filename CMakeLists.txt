cmake_minimum_required(VERSION 3.28)
project(sdat2cpp LANGUAGES CXX)

# C++17
set(CMAKE_CXX_STANDARD 17)

# Look for cwd please.
list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR})

# Detect the architecture
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(ARCH "x64")
else()
    set(ARCH "x86")
endif()

# A plain "cmake .." would otherwise compile without any -O flag
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

# Detect the build type
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(BUILD_TYPE "debug")
else()
    set(BUILD_TYPE "release")
endif()
set(EXECUTABLE_NAME "sdat2img-cpp-${ARCH}-${BUILD_TYPE}")

# Add the target
add_executable(${EXECUTABLE_NAME} sdat2img.cpp)

# For std::thread and std::async
find_package(Threads REQUIRED)
target_link_libraries(${EXECUTABLE_NAME} Threads::Threads)

# Lets the kernel copy (or reflink) an uncompressed .new.dat by itself
include(CheckCXXSymbolExists)
check_cxx_symbol_exists(copy_file_range "unistd.h" HAVE_COPY_FILE_RANGE)
if(HAVE_COPY_FILE_RANGE)
    target_compile_definitions(${EXECUTABLE_NAME} PRIVATE HAVE_COPY_FILE_RANGE)
endif()

# Find brotli for inline-decompression
find_package(Brotli)
if (Brotli_FOUND)
    message(STATUS "Brotli found")
    target_compile_definitions(${EXECUTABLE_NAME} PRIVATE HAVE_BROTLI)
    target_link_libraries(${EXECUTABLE_NAME} Brotli::decoder)
endif()

# Find zlib for reading a ROM zip directly. Prefer zlib-ng, as it's about twice
# as fast, which is most of the time for a ROM without brotli.
option(FETCH_ZLIB_NG "Download and build zlib-ng if it isn't installed" OFF)
find_path(ZLIB_NG_INCLUDE_DIR zlib-ng.h)
find_library(ZLIB_NG_LIBRARY NAMES z-ng zlib-ng zlibstatic-ng)
mark_as_advanced(ZLIB_NG_INCLUDE_DIR ZLIB_NG_LIBRARY)

if(ZLIB_NG_INCLUDE_DIR AND ZLIB_NG_LIBRARY)
    message(STATUS "zlib-ng found: ${ZLIB_NG_LIBRARY}")
    target_compile_definitions(${EXECUTABLE_NAME} PRIVATE HAVE_ZLIB HAVE_ZLIB_NG)
    target_include_directories(${EXECUTABLE_NAME} PRIVATE ${ZLIB_NG_INCLUDE_DIR})
    target_link_libraries(${EXECUTABLE_NAME} ${ZLIB_NG_LIBRARY})
elseif(FETCH_ZLIB_NG)
    message(STATUS "Downloading zlib-ng")
    include(FetchContent)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)
    set(ZLIB_COMPAT OFF)
    set(WITH_GZFILEOP OFF)
    FetchContent_Declare(zlib-ng
        GIT_REPOSITORY https://github.com/zlib-ng/zlib-ng
        GIT_TAG 12731092979c6d07f42da27da673a9f6c7b13586 # 2.3.3
        EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(zlib-ng)
    target_compile_definitions(${EXECUTABLE_NAME} PRIVATE HAVE_ZLIB HAVE_ZLIB_NG)
    target_link_libraries(${EXECUTABLE_NAME} zlib-ng::zlibstatic)
else()
    find_package(ZLIB)
    if(ZLIB_FOUND)
        message(STATUS "zlib-ng not found, using zlib")
        target_compile_definitions(${EXECUTABLE_NAME} PRIVATE HAVE_ZLIB)
        target_link_libraries(${EXECUTABLE_NAME} ZLIB::ZLIB)
    endif()
endif()

include(CheckIPOSupported)
check_ipo_supported(RESULT LTO_SUPPORTED OUTPUT LTO_ERROR)

if(LTO_SUPPORTED)
    message(STATUS "IPO / LTO enabled")
    set_property(TARGET ${EXECUTABLE_NAME} PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
else()
    message(STATUS "IPO / LTO not supported: <${LTO_ERROR}>")
endif()

install(TARGETS ${EXECUTABLE_NAME} LIBRARY DESTINATION ${CMAKE_CURRENT_BINARY_DIR})