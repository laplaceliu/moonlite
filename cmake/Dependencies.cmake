include(FetchContent)

set(LUAU_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_WEB OFF CACHE BOOL "" FORCE)
set(LUAU_EXTERN_C OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    luau
    GIT_REPOSITORY https://github.com/luau-lang/luau.git
    GIT_TAG 0.750
    GIT_SHALLOW TRUE
)

FetchContent_MakeAvailable(luau)

# Enforce LUA_USE_LONGJMP=1 and -fno-exceptions -fno-rtti on Luau.VM
# per ecs_luau_binding.md §1.3.
target_compile_definitions(Luau.VM PUBLIC LUA_USE_LONGJMP=1)
if(NOT MSVC)
    target_compile_options(Luau.VM PRIVATE -fno-exceptions -fno-rtti)
    target_compile_options(Luau.Common PRIVATE -fno-exceptions -fno-rtti)
    target_compile_options(Luau.Bytecode PRIVATE -fno-exceptions -fno-rtti)
    if(EMSCRIPTEN)
        target_compile_options(Luau.VM PRIVATE -sSUPPORT_LONGJMP=wasm)
    endif()
endif()
