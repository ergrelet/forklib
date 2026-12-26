add_executable(fork_benchmark "fork_benchmark.cpp")
target_link_libraries(fork_benchmark PRIVATE forklib)
forklib_copy_runtime_dlls(fork_benchmark)
