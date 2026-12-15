cmake_minimum_required(VERSION 3.22)
project(agx_darkroom_jni LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(ExternalProject)

# Link decoupled C++20/Vulkan film-core static library (zero Android/JNI deps inside film-core)
add_subdirectory(
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../../film-core
    ${CMAKE_CURRENT_BINARY_DIR}/film_core_build
)

# Integrate libjpeg-turbo (pinned 3.0.4) via ExternalProject_Add (required by libjpeg-turbo's CMakeLists)
set(LIBJPEG_PREFIX "${CMAKE_CURRENT_BINARY_DIR}/libjpeg_turbo_ep")
set(LIBJPEG_INSTALL_DIR "${LIBJPEG_PREFIX}/install")
set(LIBJPEG_LIB_PATH "${LIBJPEG_INSTALL_DIR}/lib/libjpeg.a")
set(LIBJPEG_INCLUDE_DIR "${LIBJPEG_INSTALL_DIR}/include")
file(MAKE_DIRECTORY "${LIBJPEG_INCLUDE_DIR}")

ExternalProject_Add(libjpeg_turbo_ep
    PREFIX "${LIBJPEG_PREFIX}"
    GIT_REPOSITORY https://github.com/libjpeg-turbo/libjpeg-turbo.git
    GIT_TAG 3.0.4
    GIT_SHALLOW TRUE
    CMAKE_GENERATOR "${CMAKE_GENERATOR}"
    CMAKE_ARGS
        -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}
        -DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}
        -DANDROID_ABI=${ANDROID_ABI}
        -DANDROID_PLATFORM=${ANDROID_PLATFORM}
        -DANDROID_STL=${ANDROID_STL}
        -DCMAKE_BUILD_TYPE=Release
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON
        -DCMAKE_INSTALL_PREFIX=${LIBJPEG_INSTALL_DIR}
        -DENABLE_SHARED=OFF
        -DENABLE_STATIC=ON
        -DWITH_TURBOJPEG=OFF
        -DWITH_JAVA=OFF
        -DWITH_SIMD=ON
    BUILD_BYPRODUCTS "${LIBJPEG_LIB_PATH}"
)

add_library(agx_libjpeg_turbo STATIC IMPORTED GLOBAL)
set_target_properties(agx_libjpeg_turbo PROPERTIES
    IMPORTED_LOCATION "${LIBJPEG_LIB_PATH}"
    INTERFACE_INCLUDE_DIRECTORIES "${LIBJPEG_INCLUDE_DIR}"
)
add_dependencies(agx_libjpeg_turbo libjpeg_turbo_ep)

add_library(agx_darkroom_jni SHARED
    agx_jni.cpp
    icc_profiles.cpp
    exif_builder.cpp
    isobmff_heic_muxer.cpp
    jpeg_srgb_encoder.cpp
)

add_dependencies(agx_darkroom_jni libjpeg_turbo_ep)

target_include_directories(agx_darkroom_jni PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${LIBJPEG_INCLUDE_DIR}
)

find_library(ANDROID_LOG_LIB log)
find_library(ANDROID_LIB android)

target_link_libraries(agx_darkroom_jni PRIVATE
    agx_film_core
    agx_libjpeg_turbo
    ${ANDROID_LOG_LIB}
    ${ANDROID_LIB}
)

target_compile_options(agx_darkroom_jni PRIVATE
    -Wall
    -Wextra
    -Wno-unused-parameter
)
