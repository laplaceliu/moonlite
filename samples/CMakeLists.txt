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
