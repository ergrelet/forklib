if(CMAKE_SIZEOF_VOID_P EQUAL 4)
  set(FORKLIB_EXT_SUFFIX "32")
else()
  set(FORKLIB_EXT_SUFFIX "64")
endif()

# Put the required DLLs next to an executable, so that it can be run in place
function(forklib_copy_runtime_dlls TARGET_NAME)
  foreach(EXT_NAME dbghelp symsrv)
    add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${PROJECT_SOURCE_DIR}/ext/${EXT_NAME}/${EXT_NAME}-${FORKLIB_EXT_SUFFIX}.dll"
        "$<TARGET_FILE_DIR:${TARGET_NAME}>/${EXT_NAME}.dll")
  endforeach()
  if(FORKLIB_BUILD_SHARED_LIB)
    add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:forklib>" "$<TARGET_FILE_DIR:${TARGET_NAME}>")
  endif()
  if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:wow64ext>" "$<TARGET_FILE_DIR:${TARGET_NAME}>")
  endif()
endfunction()

add_subdirectory("fork_test_cpp")
add_subdirectory("fork_test_c")
add_subdirectory("fork_loop_test")
add_subdirectory("fork_stdio_test")
add_subdirectory("fork_benchmark")
