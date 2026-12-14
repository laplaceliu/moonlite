cmake_minimum_required(VERSION 3.25)

project(MoonLite
    VERSION 0.1.0
    DESCRIPTION "MoonLite Web 3D Game Engine (C++23 + Luau + WebGPU)"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CompilerOptions)
include(Dependencies)

add_subdirectory(engine)

if(MOONLITE_BUILD_TOOLS)
    add_subdirectory(tools)
endif()

if(MOONLITE_BUILD_SAMPLES)
    add_subdirectory(samples)
endif()

if(MOONLITE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
