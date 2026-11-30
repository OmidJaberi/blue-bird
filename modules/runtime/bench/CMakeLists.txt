add_executable(bb_runtime_fd_bench fd_lookup_bench.c)

target_link_libraries(bb_runtime_fd_bench PRIVATE bluebird_runtime)

set_target_properties(bb_runtime_fd_bench PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bench"
)

# Also runnable as `ctest -R bench` (the scaling check, not a speed test). It is
# only built when BB_BUILD_BENCHMARKS is ON, so the regular test jobs never see it.
add_test(NAME runtime.bench_fd_scaling COMMAND bb_runtime_fd_bench --check)
set_tests_properties(runtime.bench_fd_scaling PROPERTIES
    LABELS "bench"
    TIMEOUT 300
)
