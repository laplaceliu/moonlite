add_library(moonlite_render STATIC
    src/mesh_asset.cpp
    src/forward_plus.cpp
)

target_include_directories(moonlite_render PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_render PUBLIC
    moonlite_core
    moonlite_ecs
    moonlite_rhi_webgpu
)

moonlite_configure_target(moonlite_render)
