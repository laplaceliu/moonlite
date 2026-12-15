add_library(moonlite_ecs STATIC
    src/components.cpp
    src/reflection.cpp
    src/archetype.cpp
    src/world.cpp
    src/transform_system.cpp
)

target_include_directories(moonlite_ecs PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_ecs PUBLIC
    moonlite_core
)

moonlite_configure_target(moonlite_ecs)
