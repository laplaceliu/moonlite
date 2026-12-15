# MoonLite Engine Compiler & Platform Baseline (C++23, -fno-exceptions, -fno-rtti)

option(MOONLITE_BUILD_TESTS "Build MoonLite unit and integration tests" ON)
option(MOONLITE_BUILD_TOOLS "Build MoonLite CLI tools (forge)" ON)
option(MOONLITE_BUILD_SAMPLES "Build MoonLite sample vertical slice" ON)
option(MOONLITE_ENABLE_ASAN "Enable AddressSanitizer and LeakSanitizer" OFF)
option(MOONLITE_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)
option(MOONLITE_ENABLE_LTO "Enable Link Time Optimization" OFF)
option(MOONLITE_SINGLE_THREADED "Disable worker threads (debug/test mode)" OFF)

option(MOONLITE_ENABLE_JOLT "Use JoltPhysics backend in moonlite_physics" ON)
option(MOONLITE_ENABLE_WEBGPU "Use real webgpu.h backend (wgpu-native / emdawnwebgpu)" ON)
if(EMSCRIPTEN)
    option(MOONLITE_ENABLE_SDL3 "Use SDL3 window host on native desktop" OFF)
else()
    option(MOONLITE_ENABLE_SDL3 "Use SDL3 window host on native desktop" ON)
endif()

set(MOONLITE_WGPU_SDK_DIR "/home/antigravity/sdk/wgpu" CACHE PATH "Path to wgpu-native SDK")
set(MOONLITE_EMDAWNWEBGPU_PORT "/home/antigravity/sdk/emdawnwebgpu/emdawnwebgpu_pkg/emdawnwebgpu.port.py" CACHE FILEPATH "Path to emdawnwebgpu port")
set(MOONLITE_SLANGC "/home/antigravity/sdk/slang/bin/slangc" CACHE FILEPATH "Path to slangc compiler")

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
            if(MOONLITE_ENABLE_WEBGPU AND EXISTS "${MOONLITE_EMDAWNWEBGPU_PORT}")
                target_compile_options(${target} PUBLIC "--use-port=${MOONLITE_EMDAWNWEBGPU_PORT}")
                target_link_options(${target} PUBLIC "--use-port=${MOONLITE_EMDAWNWEBGPU_PORT}")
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
find_program(MOONLITE_WASM_OPT wasm-opt HINTS "$ENV{EMSDK}/upstream/bin" "/home/antigravity/sdk/emsdk/upstream/bin")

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
