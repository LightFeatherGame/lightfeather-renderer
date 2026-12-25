cmake_minimum_required(VERSION 3.16)
project(lightfeather_renderer VERSION 1.2.0 LANGUAGES CXX)

add_library(lightfeather_renderer STATIC src/lightfeather_renderer.cpp)
target_include_directories(lightfeather_renderer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(lightfeather_renderer PUBLIC lightfeather_math d3d11 dxgi d3dcompiler user32)
