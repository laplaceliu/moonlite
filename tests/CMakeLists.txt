add_executable(moonlite_tests
    test_moonlite.cpp
)

target_link_libraries(moonlite_tests PRIVATE
    moonlite_runtime
    moonlite_net
    Luau.VM
)

if(TARGET moonlite_forge_lib)
    target_link_libraries(moonlite_tests PRIVATE moonlite_forge_lib)
    target_compile_definitions(moonlite_tests PRIVATE MOONLITE_HAS_FORGE_LIB=1)
else()
    target_compile_definitions(moonlite_tests PRIVATE MOONLITE_HAS_FORGE_LIB=0)
endif()

if(MOONLITE_ENABLE_SDL3 AND NOT EMSCRIPTEN)
    target_link_libraries(moonlite_tests PRIVATE SDL3::SDL3-static)
endif()

moonlite_configure_target(moonlite_tests)

if(EMSCRIPTEN AND MOONLITE_ENABLE_LUAU_COMPILER)
    target_link_options(moonlite_tests PRIVATE -fwasm-exceptions)
endif()

add_test(NAME moonlite_unit_tests COMMAND moonlite_tests)

if(EMSCRIPTEN)
    add_executable(moonlite_luau_size_probe luau_size_probe.cpp)
    target_link_libraries(moonlite_luau_size_probe PRIVATE moonlite_script_luau)
    moonlite_configure_target(moonlite_luau_size_probe)
    moonlite_optimize_wasm(moonlite_luau_size_probe)
endif()

add_executable(moonlite_editor_core_tests
test_editor_core.cpp
)

target_link_libraries(moonlite_editor_core_tests PRIVATE
    moonlite_editor_core
)

moonlite_configure_target(moonlite_editor_core_tests)

if(EMSCRIPTEN AND MOONLITE_ENABLE_LUAU_COMPILER)
    target_link_options(moonlite_editor_core_tests PRIVATE -fwasm-exceptions)
endif()

add_test(NAME moonlite_editor_core_tests COMMAND moonlite_editor_core_tests)

if(NOT EMSCRIPTEN AND TARGET moonlite_forge_lib)
    add_executable(moonlite_forge_daemon_tests
        test_forge_daemon.cpp
    )

    target_link_libraries(moonlite_forge_daemon_tests PRIVATE
        moonlite_forge_lib
    )

    moonlite_configure_target(moonlite_forge_daemon_tests)
    add_test(NAME moonlite_forge_daemon_tests COMMAND moonlite_forge_daemon_tests)
endif()
