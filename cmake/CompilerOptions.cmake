# MoonLite Engine Compiler & Platform Baseline (C++23, -fno-exceptions, -fno-rtti)

option(MOONLITE_BUILD_TESTS "Build MoonLite unit and integration tests" ON)
option(MOONLITE_BUILD_TOOLS "Build MoonLite CLI tools (forge)" ON)
option(MOONLITE_ENABLE_ASAN "Enable AddressSanitizer and LeakSanitizer" OFF)
option(MOONLITE_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)
option(MOONLITE_ENABLE_LTO "Enable Link Time Optimization" OFF)
option(MOONLITE_SINGLE_THREADED "Disable worker threads (debug/test mode)" OFF)

option(MOONLITE_ENABLE_JOLT "Use JoltPhysics backend in moonlite_physics" ON)
option(MOONLITE_ENABLE_WEBGPU "Use real webgpu.h backend (wgpu-native / emdawnwebgpu)" ON)
option(MOONLITE_BUILD_EDITOR_HARNESS "Build the legacy native Forge visual editor shell (EditorApp)" OFF)
if(EMSCRIPTEN)
    option(MOONLITE_ENABLE_SDL3 "Use SDL3 window host on native desktop" OFF)
    option(MOONLITE_ENABLE_WEBGL2 "Enable WebGL2 RHI fallback backend on Emscripten" ON)
else()
    option(MOONLITE_ENABLE_SDL3 "Use SDL3 window host on native desktop" ON)
    option(MOONLITE_ENABLE_WEBGL2 "Enable WebGL2 RHI fallback backend on Emscripten" OFF)
endif()

# ---------------------------------------------------------------------------
# External SDK / toolchain locations.
#
# Each value can be overridden with -D<VAR>=<path> on the CMake command line or
# through the matching environment variable. When neither is provided, a
# generic default under $HOME is used (or the tool is looked up on PATH), so no
# absolute path of a particular developer's machine is baked into the build.
# ---------------------------------------------------------------------------

# Common root for the optional SDKs (emsdk, emdawnwebgpu, slang, wgpu-native).
# Override with -DMOONLITE_SDK_ROOT=... or the MOONLITE_SDK_ROOT env var.
set(MOONLITE_SDK_ROOT "$ENV{MOONLITE_SDK_ROOT}" CACHE PATH
    "Root directory holding MoonLite SDK dependencies (default: \$HOME/.local)")
if(NOT MOONLITE_SDK_ROOT)
    set(MOONLITE_SDK_ROOT "$ENV{HOME}/.local" CACHE PATH
        "Root directory holding MoonLite SDK dependencies" FORCE)
endif()

# wgpu-native SDK: -DMOONLITE_WGPU_SDK_DIR=... or env MOONLITE_WGPU_SDK_DIR.
set(MOONLITE_WGPU_SDK_DIR "$ENV{MOONLITE_WGPU_SDK_DIR}" CACHE PATH
    "Path to wgpu-native SDK")
if(NOT MOONLITE_WGPU_SDK_DIR)
    set(MOONLITE_WGPU_SDK_DIR "${MOONLITE_SDK_ROOT}/wgpu" CACHE PATH
        "Path to wgpu-native SDK" FORCE)
endif()

# emdawnwebgpu port: -DMOONLITE_EMDAWNWEBGPU_PORT=... or env MOONLITE_EMDAWNWEBGPU_PORT.
set(MOONLITE_EMDAWNWEBGPU_PORT "$ENV{MOONLITE_EMDAWNWEBGPU_PORT}" CACHE FILEPATH
    "Path to emdawnwebgpu port")
if(NOT MOONLITE_EMDAWNWEBGPU_PORT)
    set(MOONLITE_EMDAWNWEBGPU_PORT
        "${MOONLITE_SDK_ROOT}/emdawnwebgpu/emdawnwebgpu_pkg/emdawnwebgpu.port.py"
        CACHE FILEPATH "Path to emdawnwebgpu port" FORCE)
endif()

# slangc: -DMOONLITE_SLANGC=... or env MOONLITE_SLANGC, otherwise auto-detect
# from PATH / VULKAN_SDK / the SDK root.
if(NOT DEFINED MOONLITE_SLANGC OR MOONLITE_SLANGC MATCHES "NOTFOUND$")
    if(DEFINED ENV{MOONLITE_SLANGC} AND NOT "$ENV{MOONLITE_SLANGC}" STREQUAL "")
        set(MOONLITE_SLANGC "$ENV{MOONLITE_SLANGC}" CACHE FILEPATH
            "Path to slangc compiler" FORCE)
    else()
        find_program(_MOONLITE_SLANGC_PATH NAMES slangc
            HINTS "$ENV{VULKAN_SDK}/bin" "${MOONLITE_SDK_ROOT}/slang/bin")
        if(_MOONLITE_SLANGC_PATH)
            set(MOONLITE_SLANGC "${_MOONLITE_SLANGC_PATH}" CACHE FILEPATH
                "Path to slangc compiler" FORCE)
        else()
            set(MOONLITE_SLANGC "${MOONLITE_SDK_ROOT}/slang/bin/slangc"
                CACHE FILEPATH "Path to slangc compiler" FORCE)
        endif()
    endif()
    unset(_MOONLITE_SLANGC_PATH CACHE)
endif()

function(moonlite_configure_target target)
    target_compile_features(${target} PUBLIC cxx_std_23)

    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /EHs-c- /GR-)
        target_compile_definitions(${target} PRIVATE _HAS_EXCEPTIONS=0)
    else()
        target_compile_options(${target} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wno-unused-parameter
            -fno-exceptions
            -fno-rtti
        )
        if(EMSCRIPTEN)
            target_compile_options(${target} PRIVATE
                -msimd128 -Oz -sSUPPORT_LONGJMP=wasm
                -Wno-dollar-in-identifier-extension
                -Wno-gnu-zero-variadic-macro-arguments)
            target_link_options(${target} PRIVATE
                -sSUPPORT_LONGJMP=wasm
                -sSTACK_SIZE=1048576
                -sALLOW_MEMORY_GROWTH=1
                -sMAXIMUM_MEMORY=2147483648
                -Oz
            )
            if(MOONLITE_ENABLE_WEBGPU)
                if(EXISTS "${MOONLITE_EMDAWNWEBGPU_PORT}")
                    set(_moonlite_emdawn_port "${MOONLITE_EMDAWNWEBGPU_PORT}")
                else()
                    set(_moonlite_emdawn_port "emdawnwebgpu")
                endif()
                target_compile_options(${target} PUBLIC "--use-port=${_moonlite_emdawn_port}")
                target_link_options(${target} PUBLIC "--use-port=${_moonlite_emdawn_port}")
            endif()
            if(MOONLITE_ENABLE_WEBGL2)
                target_link_options(${target} PUBLIC -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2)
            endif()
            if(NOT MOONLITE_SINGLE_THREADED)
                target_compile_options(${target} PRIVATE -pthread)
                target_link_options(${target} PRIVATE -pthread -sPTHREAD_POOL_SIZE=4)
            endif()
        endif()

        if(MOONLITE_ENABLE_ASAN)
            target_compile_options(${target} PUBLIC -fsanitize=address -fno-omit-frame-pointer -g)
            target_link_options(${target} PUBLIC -fsanitize=address)
        endif()

        if(MOONLITE_ENABLE_UBSAN)
            target_compile_options(${target} PUBLIC -fsanitize=undefined -fno-omit-frame-pointer -g)
            target_link_options(${target} PUBLIC -fsanitize=undefined)
        endif()

        if(MOONLITE_ENABLE_LTO)
            target_compile_options(${target} PRIVATE -flto)
            target_link_options(${target} PRIVATE -flto)
        endif()
    endif()

    if(MOONLITE_SINGLE_THREADED)
        target_compile_definitions(${target} PUBLIC MOONLITE_SINGLE_THREADED=1)
    else()
        target_compile_definitions(${target} PUBLIC MOONLITE_SINGLE_THREADED=0)
    endif()
endfunction()

option(MOONLITE_ENABLE_WASM_OPT "Run Binaryen wasm-opt -O3 --strip-debug on WASM outputs" ON)
find_program(MOONLITE_WASM_OPT wasm-opt
    HINTS "$ENV{EMSDK}/upstream/bin" "${MOONLITE_SDK_ROOT}/emsdk/upstream/bin")

function(moonlite_optimize_wasm target)
    if(EMSCRIPTEN AND MOONLITE_ENABLE_WASM_OPT AND MOONLITE_WASM_OPT)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND "${MOONLITE_WASM_OPT}" -O3 --strip-debug
                --enable-simd --enable-bulk-memory --enable-threads
                --enable-sign-ext --enable-nontrapping-float-to-int
                --enable-mutable-globals --enable-reference-types
                --enable-multivalue --enable-exception-handling
                "$<TARGET_FILE_DIR:${target}>/$<TARGET_FILE_BASE_NAME:${target}>.wasm"
                -o "$<TARGET_FILE_DIR:${target}>/$<TARGET_FILE_BASE_NAME:${target}>.wasm"
            COMMENT "Optimizing $<TARGET_FILE_BASE_NAME:${target}>.wasm with wasm-opt -O3 --strip-debug"
            VERBATIM
        )
    endif()
endfunction()
