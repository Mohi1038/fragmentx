if(NOT DEFINED SITE_HASH_PROBE)
  message(FATAL_ERROR "SITE_HASH_PROBE is required")
endif()
execute_process(COMMAND "${SITE_HASH_PROBE}" RESULT_VARIABLE first_rc
  OUTPUT_VARIABLE first_hash ERROR_VARIABLE first_error)
execute_process(COMMAND "${SITE_HASH_PROBE}" RESULT_VARIABLE second_rc
  OUTPUT_VARIABLE second_hash ERROR_VARIABLE second_error)
if(NOT first_rc EQUAL 0 OR NOT second_rc EQUAL 0)
  message(FATAL_ERROR "site hash probe failed\n${first_error}\n${second_error}")
endif()
if(NOT first_hash STREQUAL second_hash)
  message(FATAL_ERROR "site hash changed across fresh processes: '${first_hash}' vs '${second_hash}'")
endif()
