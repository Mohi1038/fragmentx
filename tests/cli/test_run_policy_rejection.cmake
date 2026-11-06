if(NOT DEFINED FRAGMENTX_CLI OR NOT DEFINED TEST_WORK_DIR)
  message(FATAL_ERROR "FRAGMENTX_CLI and TEST_WORK_DIR are required")
endif()

set(marker "${TEST_WORK_DIR}/fragmentx-run-policy-must-not-launch")
file(REMOVE "${marker}")
execute_process(
  COMMAND "${FRAGMENTX_CLI}" run --policy ignored-policy.json --
          "${CMAKE_COMMAND}" -E touch "${marker}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE stdout
  ERROR_VARIABLE stderr)

if(NOT result EQUAL 3)
  message(FATAL_ERROR "run must reject unavailable allocator replacement (got ${result})\n${stdout}\n${stderr}")
endif()
if(EXISTS "${marker}")
  message(FATAL_ERROR "run executed the target despite not applying its policy")
endif()
if(NOT stderr MATCHES "cannot apply a policy")
  message(FATAL_ERROR "run did not explain that policy application is unavailable\n${stderr}")
endif()
