cmake_minimum_required(VERSION 3.22)
project(agx_film_core_project LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(AGX_BUILD_CLI "Build tools/film-cli harness alongside film-core" OFF)

# 1. Dual-format DNG ingestion + OpcodeList2 GainMap + Color Matrix library (`agx_dng`)
add_subdirectory(dng)

# 2. Physical 5-stock emulsion preset library (`agx_stocks`)
add_library(agx_stocks STATIC
    stocks/film_stocks.cpp
)
target_include_directories(agx_stocks
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(agx_stocks PUBLIC cxx_std_20)

# 3. Vulkan 1.3 Compute Shaders + Pipeline + Tile/GPU Schedulers (`agx_pipeline`)
add_subdirectory(pipeline)
target_link_libraries(agx_pipeline PUBLIC agx_stocks)

# 4. Unified static library target (`agx_film_core`) with zero Android/JNI dependencies
add_library(agx_film_core STATIC
    stocks/film_core_anchor.cpp
)
target_include_directories(agx_film_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(agx_film_core
    PUBLIC
        agx_pipeline
        agx_stocks
        agx_dng
)
target_compile_features(agx_film_core PUBLIC cxx_std_20)

if(AGX_BUILD_CLI)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../tools/film-cli" "${CMAKE_CURRENT_BINARY_DIR}/film_cli_build")
endif()
