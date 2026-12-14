# MoonLite Engine Compiler & Platform Baseline (C++23, -fno-exceptions, -fno-rtti)

option(MOONLITE_BUILD_TESTS "Build MoonLite unit and integration tests" ON)
option(MOONLITE_BUILD_TOOLS "Build MoonLite CLI tools (forge)" ON)
option(MOONLITE_BUILD_SAMPLES "Build MoonLite sample vertical slice" ON)
option(MOONLITE_ENABLE_ASAN "Enable AddressSanitizer and LeakSanitizer" OFF)
option(MOONLITE_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)
option(MOONLITE_ENABLE_LTO "Enable Link Time Optimization" OFF)
option(MOONLITE_SINGLE_THREADED "Disable worker threads (debug/test mode)" OFF)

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
            target_compile_options(${target} PRIVATE -msimd128)
            target_link_options(${target} PRIVATE
                -sSUPPORT_LONGJMP=wasm
                -sALLOW_MEMORY_GROWTH=1
                -sMAXIMUM_MEMORY=2147483648
            )
            if(NOT MOONLITE_SINGLE_THREADED)
                target_compile_options(${target} PRIVATE -pthread)
                target_link_options(${target} PRIVATE -pthread)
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
