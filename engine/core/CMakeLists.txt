add_library(moonlite_core STATIC
    src/log.cpp
    src/memory.cpp
    src/hash.cpp
    src/job_system.cpp
    src/profiler.cpp
    src/task_graph.cpp
)

target_include_directories(moonlite_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

moonlite_configure_target(moonlite_core)

if(NOT EMSCRIPTEN AND NOT MOONLITE_SINGLE_THREADED)
    find_package(Threads REQUIRED)
    target_link_libraries(moonlite_core PUBLIC Threads::Threads)
endif()
