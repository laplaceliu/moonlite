add_library(moonlite_platform STATIC
    src/platform_host.cpp
    src/host_protocol.cpp
    src/sdl_platform_host.cpp
    src/input_actions.cpp
    src/worker_platform_host.cpp
)

target_include_directories(moonlite_platform PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_platform PUBLIC
    moonlite_core
)

if(MOONLITE_ENABLE_SDL3 AND NOT EMSCRIPTEN)
    target_compile_definitions(moonlite_platform PUBLIC MOONLITE_ENABLE_SDL3=1)
    target_link_libraries(moonlite_platform PRIVATE SDL3::SDL3-static)
else()
    target_compile_definitions(moonlite_platform PUBLIC MOONLITE_ENABLE_SDL3=0)
endif()

moonlite_configure_target(moonlite_platform)
