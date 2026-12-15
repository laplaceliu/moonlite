add_library(moonlite_navmesh STATIC
    src/navmesh.cpp
)

target_include_directories(moonlite_navmesh PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_navmesh PUBLIC
    moonlite_core
)

moonlite_configure_target(moonlite_navmesh)
