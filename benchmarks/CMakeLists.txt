add_executable(fragmentx_benchmarks
  allocator_benchmarks.cpp
)

add_executable(fragmentx_benchmark_workload trace_workload.cpp)
target_link_libraries(fragmentx_benchmark_workload PRIVATE fragmentx_compile_options Threads::Threads)

add_executable(fragmentx_real_workload real_workload.cpp)
target_link_libraries(fragmentx_real_workload PRIVATE fragmentx_optimizer fragmentx_compile_options Threads::Threads)
target_include_directories(fragmentx_real_workload PRIVATE ${PROJECT_SOURCE_DIR}/src)

target_link_libraries(fragmentx_benchmarks PRIVATE
  benchmark::benchmark
  fragmentx_optimizer
  fragmentx_compile_options
  Threads::Threads
)

target_include_directories(fragmentx_benchmarks PRIVATE
  ${PROJECT_SOURCE_DIR}/include
  ${PROJECT_BINARY_DIR}/include
  ${PROJECT_SOURCE_DIR}/src
)
