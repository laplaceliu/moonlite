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
