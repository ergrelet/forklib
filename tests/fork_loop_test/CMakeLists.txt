add_executable(fork_loop_test "fork_loop_test.cpp")
target_link_libraries(fork_loop_test PRIVATE forklib)
forklib_copy_runtime_dlls(fork_loop_test)

foreach(NOTIFY 0 1)
  add_test(NAME fork_loop_notify_${NOTIFY}
    COMMAND fork_loop_test 1000 ${NOTIFY}
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:fork_loop_test>")
endforeach()
add_test(NAME fork_loop_idle_threads
  COMMAND fork_loop_test 1000 1 4
  WORKING_DIRECTORY "$<TARGET_FILE_DIR:fork_loop_test>")
