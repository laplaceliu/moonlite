add_executable(moonlite_vertical_slice
    vertical_slice/main.cpp
)

target_link_libraries(moonlite_vertical_slice PRIVATE
    moonlite_runtime
)

if(NOT EMSCRIPTEN)
    target_link_libraries(moonlite_vertical_slice PRIVATE moonlite_forge_lib)
    target_compile_definitions(moonlite_vertical_slice PRIVATE MOONLITE_HAS_FORGE_LIB=1)
endif()

moonlite_configure_target(moonlite_vertical_slice)
moonlite_optimize_wasm(moonlite_vertical_slice)

# Generic project runner: boots a loose project directory, contains no game code.
add_executable(moonlite_app_runner
    app_runner/main.cpp
)

target_link_libraries(moonlite_app_runner PRIVATE
    moonlite_runtime
)

if(NOT EMSCRIPTEN)
    target_link_libraries(moonlite_app_runner PRIVATE moonlite_forge_lib)
    target_compile_definitions(moonlite_app_runner PRIVATE MOONLITE_HAS_FORGE_LIB=1)
endif()

moonlite_configure_target(moonlite_app_runner)

add_executable(moonlite_core_breach
    core_breach/core_breach_game.cpp
    core_breach/main.cpp
)

target_link_libraries(moonlite_core_breach PRIVATE
    moonlite_runtime
)

moonlite_configure_target(moonlite_core_breach)
moonlite_optimize_wasm(moonlite_core_breach)

add_executable(moonlite_windborne_isle
    windborne_isle/windborne_game.cpp
    windborne_isle/main.cpp
)

target_link_libraries(moonlite_windborne_isle PRIVATE
    moonlite_runtime
)

moonlite_configure_target(moonlite_windborne_isle)
moonlite_optimize_wasm(moonlite_windborne_isle)

add_executable(moonlite_lunar_loom
    lunar_loom/lunar_loom_setup.cpp
    lunar_loom/lunar_loom_play.cpp
    lunar_loom/lunar_loom_visuals.cpp
    lunar_loom/lunar_loom_hud.cpp
    lunar_loom/lunar_sky.cpp
    lunar_loom/main.cpp
)

target_include_directories(moonlite_lunar_loom PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lunar_loom
)

target_link_libraries(moonlite_lunar_loom PRIVATE
    moonlite_runtime
)

moonlite_configure_target(moonlite_lunar_loom)
if(EMSCRIPTEN AND MOONLITE_LUNAR_LOOM_DEBUG)
    target_link_options(moonlite_lunar_loom PRIVATE -sASSERTIONS=2 -sSTACK_OVERFLOW_CHECK=2 -g)
else()
    moonlite_optimize_wasm(moonlite_lunar_loom)
endif()

add_custom_command(TARGET moonlite_lunar_loom POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/lunar_loom/index.html
        $<TARGET_FILE_DIR:moonlite_lunar_loom>/index.html
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/lunar_loom/lunar_audio.js
        $<TARGET_FILE_DIR:moonlite_lunar_loom>/lunar_audio.js
    COMMENT "Staging Lunar Loom web shell"
)
