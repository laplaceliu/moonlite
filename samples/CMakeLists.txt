add_executable(moonlite_vertical_slice
    vertical_slice/main.cpp
)

target_link_libraries(moonlite_vertical_slice PRIVATE
    moonlite_runtime
)

moonlite_configure_target(moonlite_vertical_slice)
