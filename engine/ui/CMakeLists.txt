add_library(moonlite_ui STATIC
    src/profiler_panel.cpp
    src/ui_context.cpp
)

target_include_directories(moonlite_ui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_ui PUBLIC
    moonlite_core
    moonlite_render
)

moonlite_configure_target(moonlite_ui)
