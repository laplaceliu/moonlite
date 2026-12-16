set(MOONLITE_GENERATED_SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(MOONLITE_GENERATED_SHADER_HEADER "${MOONLITE_GENERATED_SHADER_DIR}/moonlite/render/generated_shaders.hpp")

find_package(Python3 REQUIRED COMPONENTS Interpreter)

add_custom_command(
    OUTPUT "${MOONLITE_GENERATED_SHADER_HEADER}"
    COMMAND "${Python3_EXECUTABLE}"
        "${MOONLITE_ENGINE_SOURCE_DIR}/cmake/slang_to_header.py"
        --slangc "${MOONLITE_SLANGC}"
        --shader-dir "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        --out-dir "${MOONLITE_GENERATED_SHADER_DIR}/wgsl"
        --out-header "${MOONLITE_GENERATED_SHADER_HEADER}"
    DEPENDS
        "${MOONLITE_ENGINE_SOURCE_DIR}/cmake/slang_to_header.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_cull.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/cluster_light.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/depth_prepass.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/hiz_downsample.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/pbr_forward.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/pbr_forward_lite.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/post_fx.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ui_overlay.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/object_id_pick.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/editor_gizmo.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_particles_sim.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_particles_render.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_swarm_sim.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_swarm_render.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_bullets_sim.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_bullets_render.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/skybox.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_terrain.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_terrain_lite.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_water.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_water_lite.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_foliage_cull.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_foliage_render.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_atmosphere_clouds.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_cloth_sim.slang"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/gpu_cloth_render.slang"
    COMMENT "Compiling MoonLite Slang shaders to WGSL"
    VERBATIM
)

set(MOONLITE_GENERATED_WEBGL2_SHADER_HEADER "${MOONLITE_GENERATED_SHADER_DIR}/moonlite/render/generated_webgl2_shaders.hpp")

add_custom_command(
    OUTPUT "${MOONLITE_GENERATED_WEBGL2_SHADER_HEADER}"
    COMMAND "${Python3_EXECUTABLE}"
        "${MOONLITE_ENGINE_SOURCE_DIR}/cmake/glsl_to_header.py"
        --shader-dir "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2"
        --out-header "${MOONLITE_GENERATED_WEBGL2_SHADER_HEADER}"
    DEPENDS
        "${MOONLITE_ENGINE_SOURCE_DIR}/cmake/glsl_to_header.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/pbr_forward_lite.vert"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/pbr_forward_lite.frag"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/post_fx_lite.vert"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/post_fx_lite.frag"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/ui_overlay.vert"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/ui_overlay.frag"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/skybox.vert"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/skybox.frag"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/object_id_pick.vert"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/object_id_pick.frag"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/editor_gizmo.vert"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/webgl2/editor_gizmo.frag"
    COMMENT "Embedding MoonLite WebGL2 GLSL ES 3.00 shaders"
    VERBATIM
)

add_custom_target(moonlite_shaders DEPENDS "${MOONLITE_GENERATED_SHADER_HEADER}" "${MOONLITE_GENERATED_WEBGL2_SHADER_HEADER}")

add_library(moonlite_render STATIC
    src/mesh_asset.cpp
    src/ktx2_asset.cpp
    src/font_atlas.cpp
    src/gpu_compute_systems.cpp
    src/outdoor_systems.cpp
    src/forward_plus.cpp
)

add_dependencies(moonlite_render moonlite_shaders)

target_include_directories(moonlite_render PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${MOONLITE_GENERATED_SHADER_DIR}
)

target_link_libraries(moonlite_render PUBLIC
    moonlite_core
    moonlite_ecs
    moonlite_rhi_webgpu
    moonlite_zstd
    moonlite_stb
)

moonlite_configure_target(moonlite_render)

if(EMSCRIPTEN)
    # Multilingual UI fallback font (ASCII + full GB2312 Hanzi subset) baked into the virtual FS so
    # browser builds can render Chinese and English UI text without OS font access.
    target_link_options(moonlite_render PUBLIC
        "SHELL:--embed-file ${CMAKE_CURRENT_SOURCE_DIR}/assets/ui_font.ttf@/moonlite/ui_font.ttf"
    )
endif()
