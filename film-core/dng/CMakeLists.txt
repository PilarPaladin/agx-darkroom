cmake_minimum_required(VERSION 3.22)

# Support both standalone build (e.g. build/dng-ndk) and subdirectory build under film-core/
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(agx_dng_standalone LANGUAGES C CXX)
    set(AGX_DNG_STANDALONE ON)
else()
    set(AGX_DNG_STANDALONE OFF)
endif()

include(FetchContent)

# Integrate libjxl (v0.11.1) for Samsung DNG 1.7 JPEG-XL LinearRaw decoding (Compression = 52546).
# Only pull the minimal required submodules (highway, brotli, skcms) to keep configure/build lean.
if(NOT TARGET jxl_dec)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(JPEGXL_STATIC OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_TOOLS OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_BENCHMARK OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_MANPAGES OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_DOXYGEN OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_SJPEG OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_OPENEXR OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_JPEGLI OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_JPEGLI_LIBJPEG OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_PLUGINS OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_SKCMS ON CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_JNI OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_VIEWERS OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_FUZZERS OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_DEVTOOLS OFF CACHE BOOL "" FORCE)
    set(JPEGXL_ENABLE_TRANSCODE_JPEG OFF CACHE BOOL "" FORCE)
    set(JPEGXL_BUNDLE_LIBPNG OFF CACHE BOOL "" FORCE)
    set(JPEGXL_FORCE_SYSTEM_BROTLI OFF CACHE BOOL "" FORCE)
    set(JPEGXL_FORCE_SYSTEM_HWY OFF CACHE BOOL "" FORCE)
    set(JPEGXL_FORCE_SYSTEM_LCMS2 OFF CACHE BOOL "" FORCE)

    FetchContent_Declare(
        libjxl
        GIT_REPOSITORY https://github.com/libjxl/libjxl.git
        GIT_TAG v0.11.1
        GIT_SHALLOW TRUE
        GIT_SUBMODULES
            third_party/highway
            third_party/brotli
            third_party/skcms
    )
    FetchContent_MakeAvailable(libjxl)
endif()

add_library(agx_dng STATIC
    dng_loader.cpp
    opcode_list2.cpp
    color_matrix.cpp
)

target_compile_features(agx_dng PUBLIC cxx_std_20)
set_target_properties(agx_dng PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)

target_include_directories(agx_dng
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/../include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)

target_link_libraries(agx_dng
    PRIVATE
        jxl_dec
)

if(TARGET jxl_threads)
    target_link_libraries(agx_dng PRIVATE jxl_threads)
    target_compile_definitions(agx_dng PRIVATE AGX_DNG_HAS_JXL_THREADS=1)
endif()

if(MSVC)
    target_compile_options(agx_dng PRIVATE /W4)
else()
    target_compile_options(agx_dng PRIVATE -Wall -Wextra)
endif()

option(AGX_DNG_BUILD_TESTS "Build agx_dng unit test executable" ${AGX_DNG_STANDALONE})
if(AGX_DNG_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../tests/dng_test.cpp")
    add_executable(dng_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/dng_test.cpp
    )
    target_link_libraries(dng_test PRIVATE agx_dng)
    target_compile_features(dng_test PRIVATE cxx_std_20)
endif()
