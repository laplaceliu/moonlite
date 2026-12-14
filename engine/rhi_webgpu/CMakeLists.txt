add_library(moonlite_rhi_webgpu STATIC
    src/rhi_device.cpp
    src/render_graph.cpp
)

target_include_directories(moonlite_rhi_webgpu PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_rhi_webgpu PUBLIC
    moonlite_core
    moonlite_script_luau
)

moonlite_configure_target(moonlite_rhi_webgpu)
