add_library(moonlite_net STATIC
    src/net.cpp
)

target_include_directories(moonlite_net PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_net PUBLIC
    moonlite_core
)

moonlite_configure_target(moonlite_net)
