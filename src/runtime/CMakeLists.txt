add_library(fragmentx_runtime STATIC
  config.cpp
  policy_serializer.cpp
  region_manager.cpp
  arena_manager.cpp
  size_classes.cpp
  free_list.cpp
  allocation_router.cpp
  metadata_store.cpp
  thread_cache.cpp
  allocator.cpp
)

target_include_directories(fragmentx_runtime
  PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>
    $<INSTALL_INTERFACE:include>
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(fragmentx_runtime
  PUBLIC  fragmentx_compile_options Threads::Threads ${CMAKE_DL_LIBS}
)

set_target_properties(fragmentx_runtime PROPERTIES
  POSITION_INDEPENDENT_CODE ON
)

# Native allocator replacement backends currently exist for ELF and macOS dyld.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  add_library(fragmentx_malloc SHARED malloc_replacement.cpp)
  target_include_directories(fragmentx_malloc PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_BINARY_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(fragmentx_malloc PRIVATE
    fragmentx_runtime fragmentx_compile_options Threads::Threads ${CMAKE_DL_LIBS})
  set_target_properties(fragmentx_malloc PROPERTIES
    OUTPUT_NAME "fragmentx_malloc"
    VERSION ${PROJECT_VERSION}
    SOVERSION 0
    POSITION_INDEPENDENT_CODE ON)
else()
  message(STATUS "Native allocator replacement is unavailable for ${CMAKE_SYSTEM_NAME}")
endif()
