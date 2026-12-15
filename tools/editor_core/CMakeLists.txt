add_library(moonlite_editor_core STATIC
    src/asset_resolver.cpp
    src/command_service.cpp
    src/debug_session_controller.cpp
    src/editor_core.cpp
    src/reflection_export.cpp
    src/editor_command_bus.cpp
    src/studio_snapshot.cpp
    src/studio_runtime.cpp
)

target_include_directories(moonlite_editor_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_editor_core PUBLIC
    moonlite_core
    moonlite_ecs
    moonlite_vfs
    moonlite_runtime
    moonlite_render
    moonlite_physics
    moonlite_script_luau
    moonlite_rhi_webgpu
    moonlite_platform
)

moonlite_configure_target(moonlite_editor_core)

if(EMSCRIPTEN)
    add_executable(moonlite_studio_wasm
        studio_wasm.cpp
    )

    set_target_properties(moonlite_studio_wasm PROPERTIES OUTPUT_NAME moonlite_studio)

    target_link_libraries(moonlite_studio_wasm PRIVATE
        moonlite_editor_core
        moonlite_rhi_webgpu
        moonlite_platform
        moonlite_core
    )

    moonlite_configure_target(moonlite_studio_wasm)

    target_link_options(moonlite_studio_wasm PRIVATE
        -sMODULARIZE=1
        -sEXPORT_NAME=createMoonLiteStudioWasm
        -sENVIRONMENT=worker
        -sOFFSCREENCANVAS_SUPPORT=1
        -sEXPORTED_FUNCTIONS=_malloc,_free
        -sEXPORTED_RUNTIME_METHODS=ccall,cwrap,HEAPU8,HEAPU32
        -sALLOW_MEMORY_GROWTH=1
    )

    if(MOONLITE_ENABLE_LUAU_COMPILER)
        target_link_options(moonlite_studio_wasm PRIVATE -fwasm-exceptions)
    endif()

    moonlite_optimize_wasm(moonlite_studio_wasm)
endif()
