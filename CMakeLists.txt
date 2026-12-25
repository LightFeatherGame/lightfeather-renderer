cmake_minimum_required(VERSION 3.16)
project(lightfeather_renderer VERSION 1.10.0 LANGUAGES CXX)

if(NOT TARGET lightfeather_math)
    include(FetchContent)
    FetchContent_Declare(lightfeather_math_source
        GIT_REPOSITORY https://github.com/LightFeatherGame/lightfeather-math.git
        GIT_TAG 5e202b744c8bd81ec987f4b3f78ed97f2c3fb580)
    FetchContent_MakeAvailable(lightfeather_math_source)
endif()

add_library(lightfeather_renderer STATIC
    src/lightfeather_renderer_common.cpp
    src/lightfeather_renderer_2d.cpp
    src/lightfeather_renderer_3d.cpp
    src/lightfeather_renderer_post.cpp)
target_include_directories(lightfeather_renderer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(lightfeather_renderer PUBLIC lightfeather_math d3d11 dxgi d3dcompiler user32)

