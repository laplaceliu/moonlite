add_library(moonlite_audio STATIC
    src/audio_engine.cpp
)

target_include_directories(moonlite_audio PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_audio PUBLIC
    moonlite_core
    moonlite_script_luau
)

moonlite_configure_target(moonlite_audio)
