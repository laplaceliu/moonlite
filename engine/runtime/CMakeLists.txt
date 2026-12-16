add_library(moonlite_runtime STATIC
    src/asset_database.cpp
    src/asset_manager.cpp
    src/engine.cpp
    src/material_asset.cpp
    src/scene_manager.cpp
)

target_include_directories(moonlite_runtime PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_runtime PUBLIC
    moonlite_core
    moonlite_localization
    moonlite_ecs
    moonlite_vfs
    moonlite_script_luau
    moonlite_rhi_webgpu
    moonlite_render
    moonlite_physics
    moonlite_navmesh
    moonlite_net
    moonlite_anim
    moonlite_audio
    moonlite_platform
    moonlite_ui
)

moonlite_configure_target(moonlite_runtime)
