option(MOONLITE_ENABLE_LUAU_COMPILER "Enable Luau source compiler in script_luau" ON)

add_library(moonlite_script_luau STATIC
    src/dap_server.cpp
    src/luau_vm.cpp
)

target_include_directories(moonlite_script_luau PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_script_luau PUBLIC
    moonlite_core
    moonlite_ecs
    moonlite_vfs
    Luau.VM
)

if(MOONLITE_ENABLE_LUAU_COMPILER)
    target_compile_definitions(moonlite_script_luau PUBLIC MOONLITE_ENABLE_LUAU_COMPILER=1)
    target_link_libraries(moonlite_script_luau PRIVATE Luau.Compiler)
else()
    target_compile_definitions(moonlite_script_luau PUBLIC MOONLITE_ENABLE_LUAU_COMPILER=0)
endif()

moonlite_configure_target(moonlite_script_luau)
