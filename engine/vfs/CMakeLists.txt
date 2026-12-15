add_library(moonlite_vfs STATIC
    src/gpak.cpp
    src/http_range.cpp
    src/vfs.cpp
)

target_include_directories(moonlite_vfs PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_vfs PUBLIC
    moonlite_core
    moonlite_zstd
)

moonlite_configure_target(moonlite_vfs)
