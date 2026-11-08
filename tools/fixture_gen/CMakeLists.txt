# Regenerates tests/fixtures/guitar; golden outputs come from the independent reference implementation
add_executable(guitar-fixture-gen main.cpp)
target_link_libraries(guitar-fixture-gen PRIVATE audionode::testkit)
audionode_target_defaults(guitar-fixture-gen)
