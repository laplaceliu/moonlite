add_subdirectory(editor_core)

if(NOT EMSCRIPTEN)
    add_library(moonlite_forge_lib STATIC
        forge/asset_importer.cpp
        forge/hot_reload_ws.cpp
        forge/project_scaffold.cpp
        forge/scene_editor.cpp
        forge/scene_text.cpp
        forge/editor_app.cpp
        forge/ktx2_encoder.cpp
    )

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
