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

if(MOONLITE_ENABLE_JOLT)
    target_compile_definitions(moonlite_physics PUBLIC MOONLITE_ENABLE_JOLT=1)
    target_link_libraries(moonlite_physics PRIVATE Jolt)
else()
    target_compile_definitions(moonlite_physics PUBLIC MOONLITE_ENABLE_JOLT=0)
endif()

moonlite_configure_target(moonlite_physics)
