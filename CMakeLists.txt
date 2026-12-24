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

# Find zlib for reading a ROM zip directly
find_package(ZLIB)
if (ZLIB_FOUND)
    target_compile_definitions(${EXECUTABLE_NAME} PRIVATE HAVE_ZLIB)
    target_link_libraries(${EXECUTABLE_NAME} ZLIB::ZLIB)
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