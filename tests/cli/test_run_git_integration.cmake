if(NOT DEFINED FRAGMENTX_CLI OR NOT DEFINED GIT_EXECUTABLE OR
   NOT DEFINED TEST_WORK_DIR)
  message(FATAL_ERROR "FRAGMENTX_CLI, GIT_EXECUTABLE, and TEST_WORK_DIR are required")
endif()

set(repo "${TEST_WORK_DIR}/fragmentx-git-runtime-repo")
file(REMOVE_RECURSE "${repo}")
file(MAKE_DIRECTORY "${repo}")

execute_process(COMMAND "${GIT_EXECUTABLE}" init -q "${repo}"
  RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "git init failed (${result}): ${error}")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${repo}" config user.name "FragmentX test"
  RESULT_VARIABLE result ERROR_VARIABLE error)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${repo}" config user.email "fragmentx-test@example.invalid"
  RESULT_VARIABLE result ERROR_VARIABLE error)
foreach(index RANGE 1 100)
  file(WRITE "${repo}/file-${index}.txt"
    "FragmentX native allocator integration fixture ${index}\n")
endforeach()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${repo}" add .
  RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "git add failed (${result}): ${error}")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${repo}" commit -qm "initial fixture"
  RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "git commit failed (${result}): ${error}")
endif()
file(WRITE "${repo}/file-42.txt" "modified working tree\n")

execute_process(
  COMMAND "${FRAGMENTX_CLI}" run --summary -- "${GIT_EXECUTABLE}" -C "${repo}" status --porcelain
  RESULT_VARIABLE result OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "Git under FragmentX failed (${result})\n${stdout}\n${stderr}")
endif()
if(NOT stdout MATCHES " M file-42.txt")
  message(FATAL_ERROR "Git output did not report the modified file\n${stdout}")
endif()
if(NOT stderr MATCHES "Total Allocations:[ ]+[1-9][0-9]*" OR
   NOT stderr MATCHES "Total Deallocations:[ ]+[1-9][0-9]*" OR
   NOT stderr MATCHES "Fallback Allocations:[ ]+0")
  message(FATAL_ERROR "Git did not use FragmentX allocations as required\n${stderr}")
endif()
