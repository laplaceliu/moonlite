add_library(moonlite_anim STATIC
    src/animation.cpp
    src/animator.cpp
)

target_include_directories(moonlite_anim PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_anim PUBLIC
    moonlite_core
)

moonlite_configure_target(moonlite_anim)
