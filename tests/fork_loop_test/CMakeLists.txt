add_executable(fork_loop_test "fork_loop_test.cpp")
target_link_libraries(fork_loop_test PRIVATE forklib)

# Put the required DLLs next to the executable, so that it can be run in place
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
  set(FORKLIB_EXT_SUFFIX "32")
else()
  set(FORKLIB_EXT_SUFFIX "64")
endif()
foreach(EXT_NAME dbghelp symsrv)
  add_custom_command(TARGET fork_loop_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${PROJECT_SOURCE_DIR}/ext/${EXT_NAME}/${EXT_NAME}-${FORKLIB_EXT_SUFFIX}.dll"
      "$<TARGET_FILE_DIR:fork_loop_test>/${EXT_NAME}.dll")
endforeach()
if(FORKLIB_BUILD_SHARED_LIB)
  add_custom_command(TARGET fork_loop_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "$<TARGET_FILE:forklib>" "$<TARGET_FILE_DIR:fork_loop_test>")
endif()
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
  add_custom_command(TARGET fork_loop_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "$<TARGET_FILE:wow64ext>" "$<TARGET_FILE_DIR:fork_loop_test>")
endif()

foreach(NOTIFY 0 1)
  add_test(NAME fork_loop_notify_${NOTIFY}
    COMMAND fork_loop_test 1000 ${NOTIFY}
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:fork_loop_test>")
endforeach()
