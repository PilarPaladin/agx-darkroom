cmake_minimum_required(VERSION 3.22)
project(agx_film_cli LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT TARGET agx_film_core)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../film-core" "${CMAKE_CURRENT_BINARY_DIR}/film_core_build")
endif()

add_executable(film-cli
    main.cpp
    calibration.cpp
    calibration.h
    image_writer.h
)

target_link_libraries(film-cli PRIVATE agx_film_core)
target_compile_features(film-cli PRIVATE cxx_std_20)
