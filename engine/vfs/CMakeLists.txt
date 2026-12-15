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

if(NOT EMSCRIPTEN AND NOT WIN32)
    find_package(OpenSSL QUIET)
    if(OpenSSL_FOUND)
        target_link_libraries(moonlite_vfs PRIVATE OpenSSL::SSL OpenSSL::Crypto)
        target_compile_definitions(moonlite_vfs PUBLIC MOONLITE_HAS_OPENSSL=1)
    else()
        target_compile_definitions(moonlite_vfs PUBLIC MOONLITE_HAS_OPENSSL=0)
    endif()
elseif(WIN32 AND NOT EMSCRIPTEN)
    target_link_libraries(moonlite_vfs PRIVATE winhttp)
    target_compile_definitions(moonlite_vfs PUBLIC MOONLITE_HAS_OPENSSL=0)
else()
    target_compile_definitions(moonlite_vfs PUBLIC MOONLITE_HAS_OPENSSL=0)
endif()

moonlite_configure_target(moonlite_vfs)
