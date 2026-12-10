foreach(required FRAGMENTX_CMAKE FRAGMENTX_BUILD_DIR FRAGMENTX_SOURCE_DIR
                 FRAGMENTX_BUILD_MALLOC TEST_WORK_DIR)
  if(NOT DEFINED ${required})
    message(FATAL_ERROR "${required} is required")
  endif()
endforeach()

set(prefix "${TEST_WORK_DIR}/first-prefix")
set(moved_prefix "${TEST_WORK_DIR}/relocated-prefix")
set(consumer_build "${TEST_WORK_DIR}/consumer-build")
file(REMOVE_RECURSE "${TEST_WORK_DIR}")
file(MAKE_DIRECTORY "${TEST_WORK_DIR}")

execute_process(COMMAND "${FRAGMENTX_CMAKE}" --install "${FRAGMENTX_BUILD_DIR}"
  --prefix "${prefix}" RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "cmake install failed (${result})\n${out}\n${err}")
endif()
file(RENAME "${prefix}" "${moved_prefix}")

execute_process(COMMAND "${FRAGMENTX_CMAKE}" -S
    "${FRAGMENTX_SOURCE_DIR}/tests/packaging/consumer" -B "${consumer_build}"
    "-DCMAKE_PREFIX_PATH=${moved_prefix}"
  RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "installed CMake consumer configure failed (${result})\n${out}\n${err}")
endif()
execute_process(COMMAND "${FRAGMENTX_CMAKE}" --build "${consumer_build}" --parallel 2
  RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "installed CMake consumer build failed (${result})\n${out}\n${err}")
endif()
execute_process(COMMAND "${consumer_build}/fragmentx_installed_consumer"
  RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "installed CMake consumer failed (${result})\n${out}\n${err}")
endif()

# The CLI embeds its build-tree library path. Hide that file while checking
# discovery from the relocated installation, then restore it before returning.
set(hidden_library "${FRAGMENTX_BUILD_MALLOC}.production-test-hidden")
file(RENAME "${FRAGMENTX_BUILD_MALLOC}" "${hidden_library}")
execute_process(COMMAND "${moved_prefix}/bin/fragmentx" run --summary --
    "${consumer_build}/fragmentx_installed_consumer"
  RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
file(RENAME "${hidden_library}" "${FRAGMENTX_BUILD_MALLOC}")
if(NOT result EQUAL 0)
  message(FATAL_ERROR "relocated FragmentX CLI/runtime failed (${result})\n${out}\n${err}")
endif()
if(NOT err MATCHES "FragmentX Native Allocator Runtime Summary" OR
   NOT err MATCHES "Total Allocations:[ ]+[1-9][0-9]*")
  message(FATAL_ERROR "relocated CLI did not load the installed allocator\n${err}")
endif()
