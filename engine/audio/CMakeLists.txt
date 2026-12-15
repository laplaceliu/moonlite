add_library(moonlite_audio STATIC
    src/audio_engine.cpp
    src/audio_output.cpp
    src/ogg_opus.cpp
)

target_include_directories(moonlite_audio PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(moonlite_audio PUBLIC
    moonlite_core
    moonlite_script_luau
)
if(TARGET opus)
    target_link_libraries(moonlite_audio PRIVATE opus)
    target_compile_definitions(moonlite_audio PUBLIC MOONLITE_HAS_OPUS=1)
else()
    target_compile_definitions(moonlite_audio PUBLIC MOONLITE_HAS_OPUS=0)
endif()

if(MOONLITE_ENABLE_SDL3 AND NOT EMSCRIPTEN)
    target_compile_definitions(moonlite_audio PUBLIC MOONLITE_ENABLE_SDL3=1)
    target_link_libraries(moonlite_audio PRIVATE SDL3::SDL3-static)
else()
    target_compile_definitions(moonlite_audio PUBLIC MOONLITE_ENABLE_SDL3=0)
endif()

moonlite_configure_target(moonlite_audio)
