add_library(moonlite_physics STATIC
    src/physics_world.cpp
)

target_include_directories(moonlite_physics PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_physics PUBLIC
    moonlite_core
    moonlite_ecs
)

moonlite_configure_target(moonlite_physics)
