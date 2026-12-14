add_executable(moonlite_tests
    test_moonlite.cpp
)

target_link_libraries(moonlite_tests PRIVATE
    moonlite_runtime
    Luau.VM
)

moonlite_configure_target(moonlite_tests)

add_test(NAME moonlite_unit_tests COMMAND moonlite_tests)
