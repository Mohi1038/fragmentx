add_executable(fragmentx_benchmarks
  allocator_benchmarks.cpp
)

add_executable(fragmentx_benchmark_workload trace_workload.cpp)
target_link_libraries(fragmentx_benchmark_workload PRIVATE fragmentx_compile_options Threads::Threads)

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
