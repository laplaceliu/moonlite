include(FetchContent)

# ---------------- 1. Luau 0.750 ----------------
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

target_compile_definitions(Luau.VM PUBLIC LUA_USE_LONGJMP=1)
if(NOT MSVC)
    target_compile_options(Luau.VM PRIVATE -fno-exceptions -fno-rtti)
    target_compile_options(Luau.Common PRIVATE -fno-exceptions -fno-rtti)
    target_compile_options(Luau.Bytecode PRIVATE -fno-exceptions -fno-rtti)
    if(MOONLITE_ENABLE_LTO)
        target_compile_options(Luau.VM PRIVATE -flto)
        target_compile_options(Luau.Common PRIVATE -flto)
        target_compile_options(Luau.Bytecode PRIVATE -flto)
        target_compile_options(Luau.Compiler PRIVATE -flto)
    endif()
    if(EMSCRIPTEN)
        target_compile_options(Luau.VM PRIVATE -sSUPPORT_LONGJMP=wasm -Oz -msimd128)
        target_compile_options(Luau.Common PRIVATE -Oz)
        target_compile_options(Luau.Bytecode PRIVATE -Oz)
        target_compile_options(Luau.Compiler PRIVATE -fwasm-exceptions)
        if(NOT MOONLITE_SINGLE_THREADED)
            target_compile_options(Luau.VM PRIVATE -pthread)
            target_compile_options(Luau.Common PRIVATE -pthread)
            target_compile_options(Luau.Bytecode PRIVATE -pthread)
            target_compile_options(Luau.Compiler PRIVATE -pthread)
        endif()
    endif()
endif()

# ---------------- 2. JoltPhysics v5.3.0 ----------------
if(MOONLITE_ENABLE_JOLT)
    set(CPP_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
    set(CPP_RTTI_ENABLED OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)
    set(INTERPROCEDURAL_OPTIMIZATION ${MOONLITE_ENABLE_LTO} CACHE BOOL "" FORCE)
    set(GENERATE_DEBUG_SYMBOLS OFF CACHE BOOL "" FORCE)
    set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
    set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
    set(TARGET_UNIT_TESTS OFF CACHE BOOL "" FORCE)
    set(TARGET_HELLO_WORLD OFF CACHE BOOL "" FORCE)
    set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
    set(TARGET_SAMPLES OFF CACHE BOOL "" FORCE)
    set(TARGET_VIEWER OFF CACHE BOOL "" FORCE)
    set(ENABLE_OBJECT_STREAM OFF CACHE BOOL "" FORCE)
    set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
    set(PROFILER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
    set(DISABLE_CUSTOM_ALLOCATOR ON CACHE BOOL "" FORCE)
    if(EMSCRIPTEN)
        set(USE_WASM_SIMD ON CACHE BOOL "" FORCE)
        set(USE_SSE4_1 OFF CACHE BOOL "" FORCE)
        set(USE_SSE4_2 OFF CACHE BOOL "" FORCE)
        set(USE_AVX OFF CACHE BOOL "" FORCE)
        set(USE_AVX2 OFF CACHE BOOL "" FORCE)
        set(USE_LZCNT OFF CACHE BOOL "" FORCE)
        set(USE_TZCNT OFF CACHE BOOL "" FORCE)
        set(USE_F16C OFF CACHE BOOL "" FORCE)
        set(USE_FMADD OFF CACHE BOOL "" FORCE)
    endif()

    FetchContent_Declare(
        JoltPhysics
        GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
        GIT_TAG v5.3.0
        GIT_SHALLOW TRUE
        SOURCE_SUBDIR Build
    )
    FetchContent_MakeAvailable(JoltPhysics)
    if(NOT MSVC)
        target_compile_options(Jolt PRIVATE -fno-exceptions -fno-rtti)
        if(MOONLITE_ENABLE_LTO)
            target_compile_options(Jolt PRIVATE -flto)
        endif()
        if(EMSCRIPTEN)
            target_compile_options(Jolt PRIVATE -msimd128 -Oz -include type_traits)
            if(NOT MOONLITE_SINGLE_THREADED)
                target_compile_options(Jolt PRIVATE -pthread)
            endif()
        endif()
    endif()
endif()

# ---------------- 3. SDL3 (Native Windowing) ----------------
if(MOONLITE_ENABLE_SDL3 AND NOT EMSCRIPTEN)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_AUDIO ON CACHE BOOL "" FORCE)
    set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
    set(SDL_DIALOG OFF CACHE BOOL "" FORCE)
    set(SDL_GPU OFF CACHE BOOL "" FORCE)
    set(SDL_HAPTIC ON CACHE BOOL "" FORCE)
    set(SDL_JOYSTICK ON CACHE BOOL "" FORCE)
    set(SDL_POWER OFF CACHE BOOL "" FORCE)
    set(SDL_RENDER OFF CACHE BOOL "" FORCE)
    set(SDL_SENSOR OFF CACHE BOOL "" FORCE)
    set(SDL_TRAY OFF CACHE BOOL "" FORCE)
    set(SDL_X11_XTEST OFF CACHE BOOL "" FORCE)

    FetchContent_Declare(
        SDL3
        GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
        GIT_TAG release-3.4.8
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(SDL3)
endif()

# ---------------- 4. meshoptimizer & cgltf (Asset Pipeline) ----------------
if(MOONLITE_BUILD_TOOLS OR MOONLITE_BUILD_TESTS OR MOONLITE_BUILD_SAMPLES)
    set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
    set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
    set(MESHOPT_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        meshoptimizer
        GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
        GIT_TAG v1.0.1
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(meshoptimizer)

    FetchContent_Declare(
        cgltf
        GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
        GIT_TAG v1.15
        GIT_SHALLOW TRUE
    )
    FetchContent_GetProperties(cgltf)
    if(NOT cgltf_POPULATED)
        FetchContent_Populate(cgltf)
    endif()
    add_library(cgltf INTERFACE)
    target_include_directories(cgltf INTERFACE "${cgltf_SOURCE_DIR}")
endif()

# ---------------- 5. WebGPU (wgpu-native / emdawnwebgpu) ----------------
if(MOONLITE_ENABLE_WEBGPU)
    if(EMSCRIPTEN)
        add_library(moonlite_webgpu_backend INTERFACE)
        target_compile_definitions(moonlite_webgpu_backend INTERFACE MOONLITE_HAS_WEBGPU=1 MOONLITE_WEBGPU_EMDAWN=1)
        if(EXISTS "${MOONLITE_EMDAWNWEBGPU_PORT}")
            set(_moonlite_emdawn_port "${MOONLITE_EMDAWNWEBGPU_PORT}")
        else()
            set(_moonlite_emdawn_port "emdawnwebgpu")
        endif()
        target_compile_options(moonlite_webgpu_backend INTERFACE "--use-port=${_moonlite_emdawn_port}")
        target_link_options(moonlite_webgpu_backend INTERFACE "--use-port=${_moonlite_emdawn_port}")
    elseif(EXISTS "${MOONLITE_WGPU_SDK_DIR}/include/webgpu/webgpu.h")
        add_library(moonlite_webgpu_backend INTERFACE)
        target_include_directories(moonlite_webgpu_backend INTERFACE "${MOONLITE_WGPU_SDK_DIR}/include")
        find_library(MOONLITE_WGPU_LIB NAMES wgpu_native PATHS "${MOONLITE_WGPU_SDK_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
        target_link_libraries(moonlite_webgpu_backend INTERFACE "${MOONLITE_WGPU_LIB}" dl pthread m)
        target_link_options(moonlite_webgpu_backend INTERFACE "-Wl,-rpath,${MOONLITE_WGPU_SDK_DIR}/lib")
        target_compile_definitions(moonlite_webgpu_backend INTERFACE MOONLITE_HAS_WEBGPU=1 MOONLITE_WEBGPU_WGPU_NATIVE=1)
    endif()
endif()

# ---------------- 6. Zstd (Native sys lib or FetchContent for WASM) ----------------
find_library(MOONLITE_SYS_ZSTD_LIB NAMES zstd)
if(MOONLITE_SYS_ZSTD_LIB AND NOT EMSCRIPTEN)
    add_library(moonlite_zstd INTERFACE)
    target_link_libraries(moonlite_zstd INTERFACE "${MOONLITE_SYS_ZSTD_LIB}")
    target_compile_definitions(moonlite_zstd INTERFACE MOONLITE_HAS_ZSTD=1)
else()
    set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
    set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        zstd
        GIT_REPOSITORY https://github.com/facebook/zstd.git
        GIT_TAG v1.5.7
        GIT_SHALLOW TRUE
        SOURCE_SUBDIR build/cmake
    )
    FetchContent_MakeAvailable(zstd)
    if(NOT MSVC)
        if(MOONLITE_ENABLE_LTO)
            target_compile_options(libzstd_static PRIVATE -flto)
        endif()
        if(EMSCRIPTEN)
            target_compile_options(libzstd_static PRIVATE -Oz -msimd128)
            if(NOT MOONLITE_SINGLE_THREADED)
                target_compile_options(libzstd_static PRIVATE -pthread)
            endif()
        endif()
    endif()
    add_library(moonlite_zstd INTERFACE)
    target_link_libraries(moonlite_zstd INTERFACE libzstd_static)
    target_include_directories(moonlite_zstd INTERFACE "${zstd_SOURCE_DIR}/lib")
    target_compile_definitions(moonlite_zstd INTERFACE MOONLITE_HAS_ZSTD=1)
endif()

# ---------------- 7. stb (stb_image for Forge + stb_truetype for FontAtlas) ----------------
FetchContent_Declare(
    stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG master
    GIT_SHALLOW TRUE
)
FetchContent_GetProperties(stb)
if(NOT stb_POPULATED)
    FetchContent_Populate(stb)
endif()
add_library(moonlite_stb INTERFACE)
target_include_directories(moonlite_stb SYSTEM INTERFACE "${stb_SOURCE_DIR}")

# ---------------- 8. Opus (Ogg/Opus streaming decode) ----------------
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_FIXED_POINT OFF CACHE BOOL "" FORCE)
set(OPUS_ENABLE_FLOAT_API ON CACHE BOOL "" FORCE)
if(EMSCRIPTEN OR MSVC)
    set(OPUS_DISABLE_INTRINSICS ON CACHE BOOL "" FORCE)
endif()
FetchContent_Declare(
    opus
    GIT_REPOSITORY https://github.com/xiph/opus.git
    GIT_TAG v1.5.2
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(opus)
if(MSVC)
    target_compile_options(opus PRIVATE /w)
else()
    target_compile_options(opus PRIVATE -w)
endif()
add_library(moonlite_opus ALIAS opus)
