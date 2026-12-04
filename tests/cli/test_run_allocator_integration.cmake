if(NOT DEFINED FRAGMENTX_CLI OR NOT DEFINED FRAGMENTX_SMOKE OR
   NOT DEFINED FRAGMENTX_CPP_SMOKE OR
   NOT DEFINED TEST_WORK_DIR)
  message(FATAL_ERROR "FRAGMENTX_CLI, FRAGMENTX_SMOKE, FRAGMENTX_CPP_SMOKE and TEST_WORK_DIR are required")
endif()

function(run_fragmentx label)
  execute_process(
    COMMAND "${FRAGMENTX_CLI}" run --summary ${ARGN}
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "${label}: FragmentX run failed (${result})\n${stdout}\n${stderr}")
  endif()
  if(NOT stderr MATCHES "FragmentX Native Allocator Runtime Summary")
    message(FATAL_ERROR "${label}: allocator summary missing; runtime use not proven\n${stderr}")
  endif()
  if(NOT stderr MATCHES "Total Allocations:[ ]+[1-9][0-9]*")
    message(FATAL_ERROR "${label}: no FragmentX allocations were reported\n${stderr}")
  endif()
  if(NOT stderr MATCHES "Total Deallocations:[ ]+[1-9][0-9]*")
    message(FATAL_ERROR "${label}: no FragmentX deallocations were reported\n${stderr}")
  endif()
  if(NOT stderr MATCHES "Fallback Allocations:[ ]+0")
    message(FATAL_ERROR "${label}: unexpected FragmentX system fallback\n${stderr}")
  endif()
endfunction()

run_fragmentx("default allocator" -- "${FRAGMENTX_SMOKE}")
run_fragmentx("C++ default allocator" -- "${FRAGMENTX_CPP_SMOKE}")
if(DEFINED FRAGMENTX_SQLITE_SMOKE AND NOT FRAGMENTX_SQLITE_SMOKE STREQUAL "")
  run_fragmentx("SQLite library workload" -- "${FRAGMENTX_SQLITE_SMOKE}")
  execute_process(
    COMMAND "${FRAGMENTX_CLI}" run --summary -- "${FRAGMENTX_SQLITE_SMOKE}"
    RESULT_VARIABLE sqlite_result OUTPUT_VARIABLE sqlite_stdout
    ERROR_VARIABLE sqlite_stderr)
  if(NOT sqlite_result EQUAL 0 OR
     NOT sqlite_stdout MATCHES "rows=4000 sum=10000000")
    message(FATAL_ERROR "SQLite FragmentX run failed correctness validation (${sqlite_result})\n${sqlite_stdout}\n${sqlite_stderr}")
  endif()
endif()

set(policy_file "${TEST_WORK_DIR}/fragmentx-integration-policy.json")
file(WRITE "${policy_file}" [=[{
  "version": "1.0",
  "name": "integration-policy",
  "description": "policy application integration test",
  "strategy": "test",
  "cost_value": 0,
  "estimated_improvement": 0,
  "confidence": 1,
  "arenas": [{
    "id": 7,
    "type": "GeneralPurpose",
    "label": "integration-policy-arena",
    "initial_size": 65536,
    "object_size": 0,
    "size_classes": [],
    "rationale": "integration test"
  }],
  "assignments": [{"site_hash": 0, "arena_id": 7, "confidence": 1}],
  "size_class_overrides": [{
    "min_size": 1,
    "max_size": 8192,
    "target_class": 8192,
    "target_arena_id": 7
  }]
}]=])

execute_process(
  COMMAND "${FRAGMENTX_CLI}" run --policy "${policy_file}" --summary -- "${FRAGMENTX_SMOKE}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE stdout
  ERROR_VARIABLE stderr)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "policy allocator run failed (${result})\n${stdout}\n${stderr}")
endif()
if(NOT stderr MATCHES "Active Policy:[ ]+integration-policy")
  message(FATAL_ERROR "policy was not active in target process\n${stderr}")
endif()
if(NOT stderr MATCHES "Total Allocations:[ ]+[1-9][0-9]*")
  message(FATAL_ERROR "policy run did not record FragmentX allocations\n${stderr}")
endif()
if(NOT stderr MATCHES "Policy-routed Allocations:[ ]+[1-9][0-9]*")
  message(FATAL_ERROR "policy allocations did not reach a policy arena\n${stderr}")
endif()

execute_process(
  COMMAND "${FRAGMENTX_CLI}" run --policy "${policy_file}" --summary -- "${FRAGMENTX_CPP_SMOKE}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE stdout
  ERROR_VARIABLE stderr)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "C++ policy allocator run failed (${result})\n${stdout}\n${stderr}")
endif()
if(NOT stderr MATCHES "Active Policy:[ ]+integration-policy" OR
   NOT stderr MATCHES "Total Allocations:[ ]+[1-9][0-9]*" OR
   NOT stderr MATCHES "Policy-routed Allocations:[ ]+[1-9][0-9]*" OR
   NOT stderr MATCHES "Total Deallocations:[ ]+[1-9][0-9]*")
  message(FATAL_ERROR "C++ policy did not route allocations through FragmentX\n${stderr}")
endif()

if(DEFINED FRAGMENTX_SQLITE_SMOKE AND NOT FRAGMENTX_SQLITE_SMOKE STREQUAL "")
  execute_process(
    COMMAND "${FRAGMENTX_CLI}" run --policy "${policy_file}" --summary -- "${FRAGMENTX_SQLITE_SMOKE}"
    RESULT_VARIABLE result OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
  if(NOT result EQUAL 0 OR NOT stdout MATCHES "rows=4000 sum=10000000" OR
     NOT stderr MATCHES "Policy-routed Allocations:[ ]+[1-9][0-9]*")
    message(FATAL_ERROR "SQLite policy run failed routing or output validation (${result})\n${stdout}\n${stderr}")
  endif()
endif()
