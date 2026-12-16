add_library(moonlite_rhi_webgpu STATIC
    src/rhi_device.cpp
    src/webgl2_backend.cpp
    src/render_graph.cpp
)

target_include_directories(moonlite_rhi_webgpu PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_rhi_webgpu PUBLIC
    moonlite_core
    moonlite_platform
    moonlite_script_luau
)

if(TARGET moonlite_webgpu_backend)
    target_link_libraries(moonlite_rhi_webgpu PUBLIC moonlite_webgpu_backend)
else()
    target_compile_definitions(moonlite_rhi_webgpu PUBLIC MOONLITE_HAS_WEBGPU=0)
endif()

if(EMSCRIPTEN AND MOONLITE_ENABLE_WEBGL2)
    target_compile_definitions(moonlite_rhi_webgpu PUBLIC MOONLITE_HAS_WEBGL2=1)
else()
    target_compile_definitions(moonlite_rhi_webgpu PUBLIC MOONLITE_HAS_WEBGL2=0)
endif()

moonlite_configure_target(moonlite_rhi_webgpu)
