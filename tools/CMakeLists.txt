add_executable(moonlite_forge
    forge/main.cpp
)

set_target_properties(moonlite_forge PROPERTIES OUTPUT_NAME forge)

target_link_libraries(moonlite_forge PRIVATE
    moonlite_core
    moonlite_vfs
    moonlite_script_luau
)

moonlite_configure_target(moonlite_forge)
