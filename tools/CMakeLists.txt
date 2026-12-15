add_subdirectory(editor_core)

if(NOT EMSCRIPTEN)
    set(MOONLITE_FORGE_SOURCES
        forge/asset_importer.cpp
        forge/asset_database_service.cpp
        forge/hot_reload_ws.cpp
        forge/project_scaffold.cpp
        forge/scene_editor.cpp
        forge/scene_text.cpp
        forge/ktx2_encoder.cpp
        forge/daemon.cpp
        forge/daemon_ws.cpp
    )
    if(MOONLITE_BUILD_EDITOR_HARNESS)
        list(APPEND MOONLITE_FORGE_SOURCES forge/editor_app.cpp)
    endif()

    add_library(moonlite_forge_lib STATIC ${MOONLITE_FORGE_SOURCES})

    target_include_directories(moonlite_forge_lib PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/forge
    )

    target_link_libraries(moonlite_forge_lib PUBLIC
        moonlite_editor_core
        moonlite_runtime
        meshoptimizer
        cgltf
        moonlite_stb
    )

    if(MOONLITE_BUILD_EDITOR_HARNESS)
        target_compile_definitions(moonlite_forge_lib PUBLIC MOONLITE_HAS_EDITOR_HARNESS=1)
    else()
        target_compile_definitions(moonlite_forge_lib PUBLIC MOONLITE_HAS_EDITOR_HARNESS=0)
    endif()

    moonlite_configure_target(moonlite_forge_lib)

    add_executable(moonlite_forge
        forge/main.cpp
    )

    set_target_properties(moonlite_forge PROPERTIES OUTPUT_NAME forge)

    target_link_libraries(moonlite_forge PRIVATE
        moonlite_forge_lib
    )

    moonlite_configure_target(moonlite_forge)
endif()
