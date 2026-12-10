find_package(GTest QUIET)

if(NOT GTest_FOUND)
  include(FetchContent)
  FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        v1.15.2
    GIT_SHALLOW    TRUE
  )
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
endif()

enable_testing()

add_executable(fragmentx_tests
  unit/test_size_classes.cpp
  unit/test_free_list.cpp
  unit/test_region_manager.cpp
  unit/test_arena_manager.cpp
  unit/test_metadata_store.cpp
  unit/test_allocator.cpp
  unit/test_trace_writer.cpp
  unit/test_event_recorder.cpp
  unit/test_capture_session.cpp
  unit/test_workload_model.cpp
  unit/test_compatibility.cpp
  unit/test_policy_serializer.cpp
  unit/test_policy_replay.cpp
)

target_include_directories(fragmentx_tests PRIVATE
  ${PROJECT_SOURCE_DIR}/include
  ${PROJECT_BINARY_DIR}/include
  ${PROJECT_SOURCE_DIR}/src
)

target_link_libraries(fragmentx_tests PRIVATE
  GTest::gtest_main
  fragmentx_optimizer
  fragmentx_analysis
  fragmentx_capture
  fragmentx_runtime
  fragmentx_compile_options
  Threads::Threads
)

include(GoogleTest)
gtest_discover_tests(fragmentx_tests)

add_test(NAME FragmentXRunRejectsUnappliedPolicy
  COMMAND ${CMAKE_COMMAND}
    -DFRAGMENTX_CLI=$<TARGET_FILE:fragmentx>
    -DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/cli/test_run_policy_rejection.cmake)

if(TARGET fragmentx_malloc AND
   (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin"))
  add_executable(fragmentx_malloc_smoke integration/malloc_smoke.c)
  target_link_libraries(fragmentx_malloc_smoke PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
  add_dependencies(fragmentx_malloc_smoke fragmentx_malloc)
  add_executable(fragmentx_malloc_cpp_smoke integration/malloc_cpp_smoke.cpp)
  target_compile_features(fragmentx_malloc_cpp_smoke PRIVATE cxx_std_20)
  target_link_libraries(fragmentx_malloc_cpp_smoke PRIVATE Threads::Threads)
  add_dependencies(fragmentx_malloc_cpp_smoke fragmentx_malloc)
  add_executable(fragmentx_site_hash_probe integration/site_hash_probe.cpp)
  target_link_libraries(fragmentx_site_hash_probe PRIVATE fragmentx_runtime)
  find_package(SQLite3 QUIET)
  if(SQLite3_FOUND)
    add_executable(fragmentx_sqlite_workload integration/sqlite_workload.c)
    if(TARGET SQLite3::SQLite3)
      target_link_libraries(fragmentx_sqlite_workload PRIVATE SQLite3::SQLite3)
    else()
      target_link_libraries(fragmentx_sqlite_workload PRIVATE SQLite::SQLite3)
    endif()
    set(FRAGMENTX_SQLITE_SMOKE_ARG $<TARGET_FILE:fragmentx_sqlite_workload>)
  else()
    set(FRAGMENTX_SQLITE_SMOKE_ARG "")
  endif()

  # Sanitizer runtimes also interpose allocator symbols, so loading the
  # FragmentX replacement into a sanitizer process gives an invalid test of
  # allocator semantics. The replacement path is tested in unsanitized Debug
  # and Release configurations; sanitizer builds cover the core runtime.
  if(NOT FRAGMENTX_ENABLE_ASAN AND NOT FRAGMENTX_ENABLE_TSAN AND
     NOT FRAGMENTX_ENABLE_UBSAN)
    add_test(NAME FragmentXNativeAllocatorIntegration
      COMMAND ${CMAKE_COMMAND}
        -DFRAGMENTX_CLI=$<TARGET_FILE:fragmentx>
        -DFRAGMENTX_SMOKE=$<TARGET_FILE:fragmentx_malloc_smoke>
        -DFRAGMENTX_CPP_SMOKE=$<TARGET_FILE:fragmentx_malloc_cpp_smoke>
        -DFRAGMENTX_SQLITE_SMOKE=${FRAGMENTX_SQLITE_SMOKE_ARG}
        -DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cli/test_run_allocator_integration.cmake)
  endif()

  add_test(NAME FragmentXStableSiteHashAcrossProcesses
    COMMAND ${CMAKE_COMMAND}
      -DSITE_HASH_PROBE=$<TARGET_FILE:fragmentx_site_hash_probe>
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cli/test_site_hash_stability.cmake)

  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
     NOT FRAGMENTX_ENABLE_ASAN AND NOT FRAGMENTX_ENABLE_TSAN AND
     NOT FRAGMENTX_ENABLE_UBSAN)
    find_program(FRAGMENTX_GIT_EXECUTABLE git)
    if(FRAGMENTX_GIT_EXECUTABLE)
      add_test(NAME FragmentXGitNativeAllocatorIntegration
        COMMAND ${CMAKE_COMMAND}
          -DFRAGMENTX_CLI=$<TARGET_FILE:fragmentx>
          -DGIT_EXECUTABLE=${FRAGMENTX_GIT_EXECUTABLE}
          -DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cli/test_run_git_integration.cmake)
    endif()
  endif()
endif()

if(FRAGMENTX_INSTALL AND TARGET fragmentx_malloc AND
   NOT FRAGMENTX_ENABLE_ASAN AND NOT FRAGMENTX_ENABLE_TSAN AND
   NOT FRAGMENTX_ENABLE_UBSAN)
  add_test(NAME FragmentXInstallRelocation
    COMMAND ${CMAKE_COMMAND}
      -DFRAGMENTX_CMAKE=${CMAKE_COMMAND}
      -DFRAGMENTX_BUILD_DIR=${PROJECT_BINARY_DIR}
      -DFRAGMENTX_SOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DFRAGMENTX_BUILD_MALLOC=$<TARGET_FILE:fragmentx_malloc>
      -DTEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/install-relocation
      -P ${CMAKE_CURRENT_SOURCE_DIR}/packaging/test_install_relocation.cmake)
  set_tests_properties(FragmentXInstallRelocation PROPERTIES
    RUN_SERIAL TRUE RESOURCE_LOCK fragmentx_build_artifacts)
endif()

