add_library(moonlite_localization STATIC
    src/localization.cpp
)

target_include_directories(moonlite_localization PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

moonlite_configure_target(moonlite_localization)
