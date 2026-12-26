add_executable(fork_stdio_test "fork_stdio_test.cpp")
target_link_libraries(fork_stdio_test PRIVATE forklib)
forklib_copy_runtime_dlls(fork_stdio_test)

add_test(NAME fork_stdio
  COMMAND fork_stdio_test
  WORKING_DIRECTORY "$<TARGET_FILE_DIR:fork_stdio_test>")
