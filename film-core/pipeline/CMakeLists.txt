# Compiles GLSL 450 compute shaders -> SPIR-V (Vulkan 1.3) -> embedded C++ headers
# and builds the Vulkan compute pipeline static library (`agx_pipeline`).

set(AGX_SHADERS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../shaders")
set(AGX_SPV_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_spv")
file(MAKE_DIRECTORY "${AGX_SPV_OUT_DIR}")

# Locate glslc: prefer VULKAN_SDK / PATH, fallback cleanly to Android NDK shader-tools
set(_GLSLC_HINTS "")
if(DEFINED ENV{VULKAN_SDK})
    list(APPEND _GLSLC_HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
endif()
if(DEFINED ANDROID_NDK)
    list(APPEND _GLSLC_HINTS
        "${ANDROID_NDK}/shader-tools/windows-x86_64"
        "${ANDROID_NDK}/shader-tools/linux-x86_64"
        "${ANDROID_NDK}/shader-tools/darwin-x86_64"
    )
endif()
if(DEFINED ENV{LOCALAPPDATA})
    list(APPEND _GLSLC_HINTS
        "$ENV{LOCALAPPDATA}/Android/Sdk/ndk/29.0.14206865/shader-tools/windows-x86_64"
    )
endif()

find_program(AGX_GLSLC_EXECUTABLE
    NAMES glslc glslc.exe
    HINTS ${_GLSLC_HINTS}
)

if(NOT AGX_GLSLC_EXECUTABLE)
    message(FATAL_ERROR "glslc not found! Install Vulkan SDK or set ANDROID_NDK to a valid NDK with shader-tools.")
endif()
message(STATUS "AgX FilmCore using glslc: ${AGX_GLSLC_EXECUTABLE}")

set(AGX_SHADER_NAMES
    demosaic
    downsample
    halation
    emulsion_hybrid
    emulsion_montecarlo
    dir_diffusion
    output_transform
    bake_lut3d
)

set(AGX_GENERATED_SPV_HEADERS "")
foreach(_SHADER ${AGX_SHADER_NAMES})
    set(_SRC "${AGX_SHADERS_DIR}/${_SHADER}.comp")
    set(_SPV "${AGX_SPV_OUT_DIR}/${_SHADER}.spv")
    set(_HDR "${AGX_SPV_OUT_DIR}/spv_${_SHADER}.h")

    add_custom_command(
        OUTPUT "${_SPV}" "${_HDR}"
        COMMAND "${AGX_GLSLC_EXECUTABLE}"
            --target-env=vulkan1.3
            --target-spv=spv1.5
            -O
            -I "${AGX_SHADERS_DIR}"
            "${_SRC}"
            -o "${_SPV}"
        COMMAND "${CMAKE_COMMAND}"
            "-DIN_SPV=${_SPV}"
            "-DOUT_HEADER=${_HDR}"
            "-DVAR_NAME=kSpv_${_SHADER}"
            -P "${AGX_SHADERS_DIR}/embed_spv.cmake"
        DEPENDS
            "${_SRC}"
            "${AGX_SHADERS_DIR}/common_ubo.glsl"
            "${AGX_SHADERS_DIR}/embed_spv.cmake"
        COMMENT "Compiling Vulkan 1.3 compute shader ${_SHADER}.comp -> spv_${_SHADER}.h"
        VERBATIM
    )
    list(APPEND AGX_GENERATED_SPV_HEADERS "${_HDR}")
endforeach()

add_custom_target(agx_shaders DEPENDS ${AGX_GENERATED_SPV_HEADERS})

add_library(agx_pipeline STATIC
    vk_loader.h
    vk_loader.cpp
    gpu_scheduler.h
    gpu_scheduler.cpp
    tile_scheduler.h
    tile_scheduler.cpp
    film_pipeline.cpp
    ${AGX_GENERATED_SPV_HEADERS}
)

add_dependencies(agx_pipeline agx_shaders)

target_include_directories(agx_pipeline
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${AGX_SPV_OUT_DIR}"
)

# Locate Vulkan headers without requiring link-time Vulkan SDK lib (we load dynamically via vk_loader.cpp)
if(NOT ANDROID)
    if(DEFINED ENV{VULKAN_SDK} AND EXISTS "$ENV{VULKAN_SDK}/Include/vulkan/vulkan.h")
        target_include_directories(agx_pipeline PRIVATE "$ENV{VULKAN_SDK}/Include")
    elseif(DEFINED ENV{LOCALAPPDATA} AND EXISTS "$ENV{LOCALAPPDATA}/Android/Sdk/ndk/29.0.14206865/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include/vulkan/vulkan.h")
        target_include_directories(agx_pipeline PRIVATE
            "$ENV{LOCALAPPDATA}/Android/Sdk/ndk/29.0.14206865/toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include"
        )
    else()
        find_package(Vulkan QUIET)
        if(Vulkan_INCLUDE_DIRS)
            target_include_directories(agx_pipeline PRIVATE ${Vulkan_INCLUDE_DIRS})
        endif()
    endif()
endif()

target_link_libraries(agx_pipeline
    PUBLIC
        agx_dng
)

if(UNIX AND NOT APPLE)
    target_link_libraries(agx_pipeline PRIVATE dl)
endif()

target_compile_features(agx_pipeline PUBLIC cxx_std_20)
