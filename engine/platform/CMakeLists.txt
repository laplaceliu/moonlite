add_library(moonlite_platform STATIC
    src/platform_host.cpp
)

target_include_directories(moonlite_platform PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_platform PUBLIC
    moonlite_core
)

moonlite_configure_target(moonlite_platform)
