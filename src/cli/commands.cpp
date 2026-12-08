#include "commands.hpp"
#include "text_reporter.hpp"
#include "html_reporter.hpp"

#include <fragmentx/fragmentx.hpp>
#include <fragmentx/trace.hpp>
#include <fragmentx/optimizer.hpp>
#include <fragmentx/policy.hpp>

#include "../analysis/trace_parser.hpp"
#include "../analysis/workload_model.hpp"
#include "../analysis/fragmentation.hpp"
#include "../optimizer/policy_evaluator.hpp"
#include "../optimizer/candidate_generator.hpp"

#include <iostream>
#include <fstream>
#include <chrono>
#include <filesystem>
#include <limits.h>
#include <cerrno>
#include <cstdlib>
#include <memory>
#include <iomanip>
#include <thread>
#include <string_view>

#if defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)
#  include <unistd.h>
#  include <sys/mman.h>
#  include <sys/wait.h>
#  include <poll.h>
#  include <signal.h>
#endif
#if defined(FRAGMENTX_PLATFORM_MACOS)
#  include <mach-o/dyld.h>
#endif
#if defined(FRAGMENTX_PLATFORM_WINDOWS)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <process.h>
#endif

namespace fragmentx {
namespace cli {

namespace {
const char* metric_provenance_name(MetricProvenance provenance) noexcept {
  switch (provenance) {
    case MetricProvenance::Measured: return "measured";
    case MetricProvenance::Derived: return "derived";
    case MetricProvenance::Estimated: return "estimated";
    case MetricProvenance::Unavailable: return "unavailable";
  }
  return "unavailable";
}

std::string json_escape(std::string_view value) {
  std::string escaped;
  escaped.reserve(value.size() + 2);
  for (const char ch : value) {
    if (ch == '"' || ch == '\\') escaped.push_back('\\');
    if (static_cast<unsigned char>(ch) >= 0x20) escaped.push_back(ch);
  }
  return escaped;
}

void write_metric_provenance(std::ostream& out, const SimulatedMetrics& metrics) {
  const auto& p = metrics.provenance;
  out << "\"metric_provenance\": {"
      << "\"latency\": \"" << metric_provenance_name(p.latency) << "\", "
      << "\"throughput\": \"" << metric_provenance_name(p.throughput) << "\", "
      << "\"requested_live_bytes\": \"" << metric_provenance_name(p.requested_live_bytes) << "\", "
      << "\"allocator_reserved_bytes\": \"" << metric_provenance_name(p.allocator_reserved_bytes) << "\", "
      << "\"internal_fragmentation\": \"" << metric_provenance_name(p.internal_fragmentation) << "\", "
      << "\"metadata_bytes\": \"" << metric_provenance_name(p.metadata_bytes) << "\", "
      << "\"region_reservation_slack\": \"" << metric_provenance_name(p.region_reservation_slack) << "\", "
      << "\"external_fragmentation\": \"" << metric_provenance_name(p.external_fragmentation) << "\"}, "
      << "\"source_trace_multithreaded\": " << (metrics.source_trace_is_multithreaded ? "true" : "false") << ", "
      << "\"replayed_concurrently\": " << (metrics.concurrent_replay ? "true" : "false") << ", "
      << "\"original_schedule_reproduced\": " << (metrics.original_schedule_reproduced ? "true" : "false") << ", "
      << "\"fidelity_notes\": \"" << json_escape(metrics.fidelity_notes) << "\"";
}
} // namespace

int cmd_doctor() {
  std::cout << "\nChecking FragmentX system environment...\n\n";
  bool checks_passed = true;

  // Check 1: Virtual memory mmap support
#if defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)
  void* ptr = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (ptr != MAP_FAILED) {
    std::cout << "  \033[32m✔\033[0m Virtual memory reservation (mmap anonymous): SUPPORTED\n";
    ::munmap(ptr, 4096);
  } else {
    std::cout << "  \033[31m✘\033[0m Virtual memory reservation (mmap anonymous): FAILED\n";
    checks_passed = false;
  }
#else
  std::cout << "  \033[33m?\033[0m Platform virtual memory: Windows VirtualAlloc\n";
#endif

  // Check 2: Page size
#if defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)
  long ps = ::sysconf(_SC_PAGESIZE);
#elif defined(FRAGMENTX_PLATFORM_WINDOWS)
  SYSTEM_INFO system_info{};
  ::GetSystemInfo(&system_info);
  long ps = static_cast<long>(system_info.dwPageSize);
#else
  long ps = 4096;
#endif
  if (ps > 0) {
    std::cout << "  \033[32m✔\033[0m System page size: " << ps << " bytes\n";
  } else {
    std::cout << "  \033[31m✘\033[0m System page size: FAILED\n";
    checks_passed = false;
  }

  // Check 3: Clock resolution
#if defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)
  struct timespec res{};
  if (::clock_getres(CLOCK_MONOTONIC, &res) == 0 && res.tv_sec >= 0 &&
      res.tv_nsec >= 0) {
    const auto resolution_ns =
        static_cast<uint64_t>(res.tv_sec) * 1'000'000'000ULL +
        static_cast<uint64_t>(res.tv_nsec);
    std::cout << "  \033[32m✔\033[0m Monotonic timer resolution: "
              << resolution_ns << " ns\n";
  } else {
    std::cout << "  \033[31m✘\033[0m Monotonic timer resolution: FAILED\n";
    checks_passed = false;
  }
#endif

  // Check 4: Interposition capabilities
#if defined(FRAGMENTX_PLATFORM_LINUX)
  std::cout << "  \033[32m✔\033[0m Dynamic linker interposition (LD_PRELOAD): AVAILABLE\n";
#elif defined(FRAGMENTX_PLATFORM_MACOS)
  std::cout << "  \033[33m!\033[0m Dynamic linker interposition (DYLD_INSERT_LIBRARIES): Limited on macOS SIP\n";
  std::cout << "    (Use Instrumented mode or Replay mode for full fidelity)\n";
#endif

  if (checks_passed) {
    std::cout << "\n\033[32mEnvironment checks passed. Target allocator coverage "
                 "and production suitability were not tested.\033[0m\n\n";
  } else {
    std::cout << "\n\033[31mOne or more required environment checks failed.\033[0m\n\n";
  }
  return checks_passed ? 0 : 1;
}

int cmd_version() {
  std::cout << "FragmentX v" << FRAGMENTX_VERSION << " (C++20)\n";
  std::cout << "Adaptive Memory Allocation and Heap Optimization Toolkit\n";
  return 0;
}

int cmd_analyze(const std::string& trace_path, bool json_output) {
  auto db = analysis::TraceParser::parse(trace_path);
  if (!db.error.empty()) {
    std::cerr << "Error parsing trace: " << db.error << "\n";
    return 1;
  }

  auto model = analysis::WorkloadModelBuilder::build(db);
  auto frag  = analysis::FragmentationAnalyzer::analyze(model, db);

  if (json_output) {
    std::cout << "{\n"
              << "  \"total_allocations\": " << model.total_allocations << ",\n"
              << "  \"total_deallocations\": " << model.total_deallocations << ",\n"
              << "  \"requested_bytes\": " << model.total_requested_bytes << ",\n"
              << "  \"internal_fragmentation\": " << frag.internal.aggregate_waste_fraction << "\n"
              << "}\n";
  } else {
    TextReporter::print_banner(std::cout);
    TextReporter::print_workload_summary(model, std::cout);
    TextReporter::print_fragmentation_analysis(frag, std::cout);
  }
  return 0;
}

int cmd_report(const std::string& trace_path, const std::string& output_path, const std::string& format) {
  auto db = analysis::TraceParser::parse(trace_path);
  if (!db.error.empty()) {
    std::cerr << "Error parsing trace: " << db.error << "\n";
    return 1;
  }

  auto model = analysis::WorkloadModelBuilder::build(db);
  auto frag  = analysis::FragmentationAnalyzer::analyze(model, db);

  APMOptimizer optimizer;
  PolicySearchConfig cfg;
  auto opt_result = optimizer.optimize(model, trace_path, cfg);

  if (format == "html") {
    if (HtmlReporter::generate_report(output_path, model, frag, &opt_result)) {
      std::cout << "\033[32m✔ HTML Report written to: " << output_path << "\033[0m\n";
      return 0;
    } else {
      std::cerr << "Failed to write HTML report to " << output_path << "\n";
      return 1;
    }
  } else {
    // Text output to file or stdout
    std::ofstream ofs(output_path);
    std::ostream& out = ofs.is_open() ? ofs : std::cout;
    TextReporter::print_banner(out);
    TextReporter::print_workload_summary(model, out);
    TextReporter::print_fragmentation_analysis(frag, out);
    TextReporter::print_optimization_result(opt_result, out);
    std::cout << "\033[32m✔ Report written to: " << output_path << "\033[0m\n";
    return 0;
  }
}

int cmd_optimize(const std::string& trace_path, const std::string& policy_out) {
  std::cout << "Analyzing workload from " << trace_path << "...\n";
  auto db = analysis::TraceParser::parse(trace_path);
  if (!db.error.empty()) {
    std::cerr << "Error parsing trace: " << db.error << "\n";
    return 1;
  }

  auto model = analysis::WorkloadModelBuilder::build(db);

  APMOptimizer optimizer;
  PolicySearchConfig cfg;
  cfg.progress_callback = [](double p) {
    int bar_width = 30;
    std::cout << "\rSearching policies: [";
    int pos = static_cast<int>(bar_width * p);
    for (int i = 0; i < bar_width; ++i) {
      if (i < pos) std::cout << "=";
      else if (i == pos) std::cout << ">";
      else std::cout << " ";
    }
    std::cout << "] " << int(p * 100.0) << "%" << std::flush;
  };

  auto result = optimizer.optimize(model, trace_path, cfg);
  std::cout << "\n\n";

  if (!result.error_message.empty()) {
    std::cerr << "Empirical optimization failed: " << result.error_message << "\n";
    return 1;
  }

  TextReporter::print_optimization_result(result, std::cout);

  const std::string report_path = policy_out + ".report.json";
  std::ofstream report(report_path);
  if (!report.is_open()) {
    std::cerr << "Failed to write empirical report to " << report_path << "\n";
    return 1;
  }
  std::error_code trace_size_error;
  const auto trace_bytes = std::filesystem::file_size(trace_path, trace_size_error);
#if defined(FRAGMENTX_PLATFORM_LINUX)
  constexpr const char* platform_name = "Linux";
#elif defined(FRAGMENTX_PLATFORM_MACOS)
  constexpr const char* platform_name = "macOS";
#elif defined(FRAGMENTX_PLATFORM_WINDOWS)
  constexpr const char* platform_name = "Windows";
#else
  constexpr const char* platform_name = "unknown";
#endif
#if defined(_MSC_VER)
  const std::string compiler_name = "MSVC " + std::to_string(_MSC_FULL_VER);
#elif defined(__VERSION__)
  const std::string compiler_name = __VERSION__;
#else
  const std::string compiler_name = "unknown";
#endif
  report << std::setprecision(12)
         << "{\n  \"fragmentx_version\": \"" << FRAGMENTX_VERSION << "\",\n"
         << "  \"platform\": \"" << platform_name << "\",\n"
         << "  \"compiler\": \"" << compiler_name << "\",\n"
         << "  \"build_type\": \"" << FRAGMENTX_BUILD_TYPE << "\",\n"
         << "  \"logical_cpu_count\": " << std::thread::hardware_concurrency() << ",\n"
         << "  \"trace\": \"" << std::filesystem::path(trace_path).filename().string()
         << "\",\n  \"trace_bytes\": " << (trace_size_error ? 0 : trace_bytes)
         << ",\n  \"repetitions\": 5,\n  \"baseline_allocator\": \"system malloc/free\",\n  \"baseline\": {\n"
         << "    \"latency_ns_per_operation\": " << result.baseline.metrics.latency_ns_per_operation << ",\n"
         << "    \"throughput_operations_per_second\": " << result.baseline.metrics.throughput_operations_per_second << ",\n"
         << "    \"peak_live_requested_bytes\": " << result.baseline.metrics.peak_live_requested_bytes << ",\n"
         << "    \"peak_reserved_bytes\": " << result.baseline.metrics.peak_allocator_reserved_bytes << ",\n"
         << "    \"internal_fragmentation\": " << result.baseline.metrics.measured_internal_fragmentation << ",\n    ";
  write_metric_provenance(report, result.baseline.metrics);
  report << "\n  },\n"
         << "  \"candidates\": [\n";
  for (std::size_t i = 0; i < result.ranked_candidates.size(); ++i) {
    const auto& candidate = result.ranked_candidates[i];
    const auto& m = candidate.evaluation.metrics;
    report << "    {\"strategy\": \"" << json_escape(candidate.strategy_name)
           << "\", \"passed_constraints\": " << (candidate.evaluation.passes_constraints ? "true" : "false")
           << ", \"constraint_reason\": \"" << json_escape(candidate.evaluation.violation_reason) << "\""
           << ", \"latency_ns_per_operation\": " << m.latency_ns_per_operation
           << ", \"allocation_latency_ns\": " << m.allocation_latency_ns
           << ", \"deallocation_latency_ns\": " << m.deallocation_latency_ns
           << ", \"throughput_operations_per_second\": " << m.throughput_operations_per_second
           << ", \"peak_live_requested_bytes\": " << m.peak_live_requested_bytes
           << ", \"peak_reserved_bytes\": " << m.peak_allocator_reserved_bytes
           << ", \"peak_metadata_bytes\": " << m.peak_metadata_bytes
           << ", \"internal_fragmentation\": " << m.measured_internal_fragmentation
           << ", \"reserved_region_slack_bytes\": " << m.reserved_region_slack_bytes
           << ", \"cost\": " << m.cost_value << ", ";
    write_metric_provenance(report, m);
    report << "}"
           << (i + 1 < result.ranked_candidates.size() ? "," : "") << "\n";
  }
  report << "  ],\n  \"external_fragmentation_available\": false,\n  \"selected_strategy\": \""
         << (result.best_candidate ? json_escape(result.best_candidate->strategy_name) : "") << "\"\n}\n";
  if (!report.good()) {
    std::cerr << "Failed while writing empirical report to " << report_path << "\n";
    return 1;
  }
  std::cout << "Empirical report written to: " << report_path << "\n";

  if (result.best_candidate) {
    if (PolicySerializer::save(result.best_candidate->policy, policy_out)) {
      std::cout << "\033[32m✔ Optimized policy saved to: " << policy_out << "\033[0m\n\n";
      return 0;
    } else {
      std::cerr << "Failed to save policy to " << policy_out << "\n";
      return 1;
    }
  } else {
    std::cout << "No candidate policy passed performance constraints.\n";
    return 3;
  }
}

int cmd_benchmark(const std::string& trace_path, const std::string& policy_path, int runs) {
  if (runs < 1) {
    std::cerr << "--runs must be at least 1\n";
    return 2;
  }
  AllocationPolicy candidate = optimizer::CandidateGenerator::make_baseline();
  if (!policy_path.empty()) {
    auto loaded = PolicyLoader::load(policy_path);
    if (!loaded) {
      std::cerr << "Error loading policy: " << PolicyLoader::last_error() << "\n";
      return 1;
    }
    candidate = std::move(*loaded);
  }
  std::string error;
  const auto baseline = optimizer::PolicyEvaluator::replay(candidate, trace_path,
      static_cast<uint32_t>(runs), true, &error);
  if (!baseline.empirically_measured) {
    std::cerr << "System allocator replay failed: " << error << "\n";
    return 1;
  }
  const auto measured = optimizer::PolicyEvaluator::replay(candidate, trace_path,
      static_cast<uint32_t>(runs), false, &error);
  if (!measured.empirically_measured) {
    std::cerr << "FragmentX replay failed: " << error << "\n";
    return 1;
  }
  std::cout << "\nEmpirical ordered trace replay (" << runs << " repetitions)\n"
            << "  System allocator: " << baseline.latency_ns_per_operation << " ns/op, "
            << baseline.throughput_operations_per_second << " ops/s, peak live "
            << baseline.peak_live_requested_bytes << " B, internal fragmentation "
            << baseline.measured_internal_fragmentation * 100.0 << "%\n"
            << "  FragmentX:        " << measured.latency_ns_per_operation << " ns/op, "
            << measured.throughput_operations_per_second << " ops/s, peak live "
            << measured.peak_live_requested_bytes << " B, internal fragmentation "
            << measured.measured_internal_fragmentation * 100.0 << "%\n"
            << "  FragmentX reserved-region slack bytes: " << measured.reserved_region_slack_bytes << "\n"
            << "  Internal fragmentation is derived from requested and allocator-reported usable/capacity bytes.\n"
            << "  Reserved-region slack is a virtual reservation difference, not RSS.\n"
            << "  Source trace multithreaded: " << (measured.source_trace_is_multithreaded ? "yes" : "no")
            << "; replayed concurrently: no; original schedule reproduced: no.\n"
            << "  External fragmentation is unavailable: runtime free-space topology is not exposed.\n";
  return 0;
}

int cmd_compare(const std::string& baseline, const std::string& candidate, const std::string& trace_path) {
  if (baseline != "system-malloc" && baseline != "system") {
    std::cerr << "This build supports system-malloc as the CLI comparison baseline; "
                 "external allocator comparison is available through the benchmark runner.\n";
    return 2;
  }
  return cmd_benchmark(trace_path, candidate, 1);
}

int cmd_policy_inspect(const std::string& policy_path) {
  auto pol = PolicyLoader::load(policy_path);
  if (!pol) {
    std::cerr << "Failed to load policy: " << PolicyLoader::last_error() << "\n";
    return 1;
  }
  TextReporter::print_policy_details(*pol, std::cout);
  return 0;
}

int cmd_capture(int argc, char** argv) {
  if (argc < 1) {
    std::cerr << "Usage: fragmentx capture [--output <file>] -- <command> [args...]\n";
    return 2;
  }

  std::string output_file = "workload.fxtrace";
  int cmd_start = -1;

  for (int i = 0; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--output" && i + 1 < argc) {
      output_file = argv[++i];
    } else if (arg == "--") {
      cmd_start = i + 1;
      break;
    }
  }

  if (cmd_start == -1 || cmd_start >= argc) {
    std::cerr << "Error: No target command specified after '--'.\n";
    return 2;
  }

#if defined(FRAGMENTX_PLATFORM_LINUX) && defined(FRAGMENTX_INTERPOSE_PATH)
  const char* preload_variable = "LD_PRELOAD";
#elif defined(FRAGMENTX_PLATFORM_MACOS) && defined(FRAGMENTX_INTERPOSE_PATH)
  const char* preload_variable = "DYLD_INSERT_LIBRARIES";
#endif
#if (defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)) && defined(FRAGMENTX_INTERPOSE_PATH)
  std::string interpose_path = FRAGMENTX_INTERPOSE_PATH;
  if (::access(interpose_path.c_str(), R_OK) != 0) {
    char executable[PATH_MAX]{};
#  if defined(FRAGMENTX_PLATFORM_LINUX)
    const ssize_t length = ::readlink("/proc/self/exe", executable, sizeof(executable) - 1);
    if (length > 0) executable[length] = '\0';
#  else
    uint32_t length = static_cast<uint32_t>(sizeof(executable));
    if (_NSGetExecutablePath(executable, &length) != 0) executable[0] = '\0';
#  endif
    std::string executable_path = executable;
    const std::size_t slash = executable_path.find_last_of('/');
    if (slash != std::string::npos) {
#  if defined(FRAGMENTX_PLATFORM_LINUX)
      interpose_path = executable_path.substr(0, slash) + "/../lib/libfragmentx_interpose.so";
#  else
      interpose_path = executable_path.substr(0, slash) + "/../lib/libfragmentx_interpose.dylib";
#  endif
    }
  }
  if (::access(interpose_path.c_str(), R_OK) != 0) {
    std::cerr << "Process capture library was not found at " << interpose_path << "\n";
    std::cerr << "Fallback: rebuild/instrument the target with <fragmentx/instrumentation.hpp> and "
                 "wrap it in fragmentx::CaptureSession. Arbitrary binaries cannot be source-instrumented automatically.\n";
    return 3;
  }
  const char* existing_preload = std::getenv(preload_variable);
  std::string preload = interpose_path;
  if (existing_preload && *existing_preload) {
    preload += ":";
    preload += existing_preload;
  }
  if (::setenv(preload_variable, preload.c_str(), 1) != 0 ||
      ::setenv("FRAGMENTX_TRACE_OUTPUT", output_file.c_str(), 1) != 0 ||
      ::setenv("FRAGMENTX_TRACE_MODE", "initial", 1) != 0 ||
      ::unsetenv("FRAGMENTX_TRACE_OWNER_PID") != 0) {
    std::perror("Unable to configure process capture");
    return 1;
  }
  if (::unlink(output_file.c_str()) != 0 && errno != ENOENT) {
    std::perror("Unable to prepare trace output");
    return 1;
  }

  std::cout << "Capturing allocations to " << output_file << "\n"
            << "Target command: " << argv[cmd_start] << "\n";
  const pid_t pid = ::fork();
  if (pid == 0) {
    ::execvp(argv[cmd_start], &argv[cmd_start]);
    std::perror("execvp failed");
    _exit(errno == ENOENT ? 127 : 126);
  }
  const int fork_error = errno;
  ::unsetenv(preload_variable);
  ::unsetenv("FRAGMENTX_TRACE_OUTPUT");
  ::unsetenv("FRAGMENTX_TRACE_MODE");
  ::unsetenv("FRAGMENTX_TRACE_OWNER_PID");
  if (pid < 0) {
    errno = fork_error;
    std::perror("fork failed");
    return 1;
  }

  int status = 0;
  while (::waitpid(pid, &status, 0) < 0) {
    if (errno == EINTR) continue;
    std::perror("waitpid failed");
    return 1;
  }

  std::error_code file_error;
  const auto trace_size = std::filesystem::file_size(output_file, file_error);
  if (file_error || trace_size < sizeof(TraceHeader) + sizeof(TraceRecordHeader)) {
    std::cerr << "Capture failed: no complete trace was produced. The target may be "
                 "static, run in secure-execution mode, or have blocked dynamic-loader injection.\n";
    std::cerr << "Fallback: source-instrument allocation sites with <fragmentx/instrumentation.hpp> "
                 "and run them inside a fragmentx::CaptureSession.\n";
    return 1;
  }
  std::unique_ptr<TraceReader> trace_reader(TraceReader::create_file_reader());
  if (!trace_reader->open(output_file)) {
    std::cerr << "Capture produced an invalid trace: " << trace_reader->error() << "\n";
    return 1;
  }
  TraceRecordType record_type{};
  std::vector<uint8_t> record_payload;
  while (trace_reader->next_record(record_type, record_payload)) {}
  if (!trace_reader->error().empty()) {
    std::cerr << "Capture produced an incomplete trace: " << trace_reader->error() << "\n";
    return 1;
  }
  std::cout << "Capture complete: " << output_file << " ("
            << trace_size << " bytes)\n";
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  return 1;
#else
  std::cerr << "This platform has no native process-capture backend in this build. "
               "Use <fragmentx/instrumentation.hpp> with CaptureSession in a rebuilt target; "
               "no trace was written.\n";
  return 3;
#endif
}

int cmd_run(int argc, char** argv) {
  if (argc < 1) {
    std::cerr << "Usage: fragmentx run [--policy <policy.json>] [--summary] -- <command> [args...]\n";
    return 2;
  }

  std::string policy_file;
  bool summary_requested = false;
  int cmd_start = -1;
#if defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)
  struct PolicyStatusFileCleanup {
    std::string path;
    ~PolicyStatusFileCleanup() {
      if (!path.empty()) (void)::unlink(path.c_str());
    }
  } policy_status_file;
#endif

  for (int i = 0; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--policy" && i + 1 < argc) {
      policy_file = argv[++i];
    } else if (arg == "--summary") {
      summary_requested = true;
    } else if (arg == "--") {
      cmd_start = i + 1;
      break;
    }
  }

  if (cmd_start == -1 || cmd_start >= argc) {
    std::cerr << "Error: No target command specified after '--'.\n";
    return 2;
  }

  std::string canonical_policy_path;
  if (!policy_file.empty()) {
    std::error_code ec;
    if (!std::filesystem::exists(policy_file, ec)) {
      std::cerr << "FragmentX cannot apply a policy: file not found: " << policy_file << "\n";
      return 3;
    }
    auto pol = PolicyLoader::load(policy_file);
    if (!pol) {
      std::cerr << "FragmentX cannot apply a policy: invalid policy file '" << policy_file
                << "': " << PolicyLoader::last_error() << "\n";
      return 3;
    }
    canonical_policy_path = std::filesystem::absolute(policy_file, ec).string();
  }

#if (defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)) && defined(FRAGMENTX_MALLOC_PATH)
#  if defined(FRAGMENTX_PLATFORM_LINUX)
  const char* preload_variable = "LD_PRELOAD";
#  else
  const char* preload_variable = "DYLD_INSERT_LIBRARIES";
#  endif

  std::string malloc_path = FRAGMENTX_MALLOC_PATH;
  if (::access(malloc_path.c_str(), R_OK) != 0) {
    char executable[PATH_MAX]{};
#  if defined(FRAGMENTX_PLATFORM_LINUX)
    const ssize_t length = ::readlink("/proc/self/exe", executable, sizeof(executable) - 1);
    if (length > 0) executable[length] = '\0';
#  else
    uint32_t length = static_cast<uint32_t>(sizeof(executable));
    if (_NSGetExecutablePath(executable, &length) != 0) executable[0] = '\0';
#  endif
    std::string executable_path = executable;
    const std::size_t slash = executable_path.find_last_of('/');
    if (slash != std::string::npos) {
#  if defined(FRAGMENTX_PLATFORM_LINUX)
      malloc_path = executable_path.substr(0, slash) + "/../lib/libfragmentx_malloc.so";
      if (::access(malloc_path.c_str(), R_OK) != 0) {
        malloc_path = executable_path.substr(0, slash) + "/libfragmentx_malloc.so";
      }
#  else
      malloc_path = executable_path.substr(0, slash) + "/../lib/libfragmentx_malloc.dylib";
      if (::access(malloc_path.c_str(), R_OK) != 0) {
        malloc_path = executable_path.substr(0, slash) + "/libfragmentx_malloc.dylib";
      }
#  endif
    }
  }

  if (::access(malloc_path.c_str(), R_OK) != 0) {
    std::cerr << "FragmentX native allocator library was not found at " << malloc_path << "\n";
    return 3;
  }

  const char* existing_preload = std::getenv(preload_variable);
  std::string preload = malloc_path;
  if (existing_preload && *existing_preload) {
    preload += ":";
    preload += existing_preload;
  }

  if (::setenv(preload_variable, preload.c_str(), 1) != 0) {
    std::perror("Unable to set preload variable");
    return 1;
  }

  if (!canonical_policy_path.empty()) {
    if (::setenv("FRAGMENTX_POLICY", canonical_policy_path.c_str(), 1) != 0) {
      std::perror("Unable to set FRAGMENTX_POLICY");
      return 1;
    }
    char status_path[] = "/tmp/fragmentx-policy-status-XXXXXX";
    const int status_file_fd = ::mkstemp(status_path);
    if (status_file_fd < 0) {
      std::perror("Unable to create policy status file");
      return 1;
    }
    (void)::close(status_file_fd);
    policy_status_file.path = status_path;
    if (::setenv("FRAGMENTX_POLICY_STATUS_FILE",
                 policy_status_file.path.c_str(), 1) != 0) {
      std::perror("Unable to configure policy status file");
      return 1;
    }
  } else {
    ::unsetenv("FRAGMENTX_POLICY");
    ::unsetenv("FRAGMENTX_POLICY_STATUS_FILE");
  }

  if (summary_requested) {
    ::setenv("FRAGMENTX_SUMMARY", "1", 1);
  } else {
    ::unsetenv("FRAGMENTX_SUMMARY");
  }

  int status_pipe[2] = {-1, -1};
  if (::pipe(status_pipe) != 0) {
    std::perror("Unable to create allocator status pipe");
    return 1;
  }
  const std::string status_fd = std::to_string(status_pipe[1]);
  if (::setenv("FRAGMENTX_RUNTIME_STATUS_FD", status_fd.c_str(), 1) != 0) {
    std::perror("Unable to configure allocator status pipe");
    ::close(status_pipe[0]);
    ::close(status_pipe[1]);
    return 1;
  }

  const pid_t pid = ::fork();
  if (pid == 0) {
    ::close(status_pipe[0]);
    ::execvp(argv[cmd_start], &argv[cmd_start]);
    std::perror("execvp failed");
    _exit(errno == ENOENT ? 127 : 126);
  }

  const int fork_error = errno;
  ::close(status_pipe[1]);
  ::unsetenv(preload_variable);
  ::unsetenv("FRAGMENTX_POLICY");
  ::unsetenv("FRAGMENTX_POLICY_STATUS_FILE");
  ::unsetenv("FRAGMENTX_SUMMARY");
  ::unsetenv("FRAGMENTX_RUNTIME_STATUS_FD");

  if (pid < 0) {
    ::close(status_pipe[0]);
    errno = fork_error;
    std::perror("fork failed");
    return 1;
  }

  pollfd status_event{status_pipe[0], POLLIN | POLLHUP, 0};
  int poll_result;
  do {
    poll_result = ::poll(&status_event, 1, 10000);
  } while (poll_result < 0 && errno == EINTR);
  char runtime_status = '\0';
  if (poll_result > 0 && (status_event.revents & POLLIN)) {
    ssize_t bytes_read;
    do {
      bytes_read = ::read(status_pipe[0], &runtime_status, sizeof(runtime_status));
    } while (bytes_read < 0 && errno == EINTR);
    if (bytes_read != static_cast<ssize_t>(sizeof(runtime_status)))
      runtime_status = '\0';
  }

  if (poll_result <= 0 || runtime_status != 'R') {
    ::close(status_pipe[0]);
    // LD_PRELOAD/DYLD_INSERT_LIBRARIES can be ignored for protected binaries.
    // Stop the target before it can run under an unintended system allocator.
    (void)::kill(pid, SIGKILL);
    int ignored_status = 0;
    while (::waitpid(pid, &ignored_status, 0) < 0 && errno == EINTR) {}
    std::cerr << "FragmentX allocator initialization was not confirmed for target '"
              << argv[cmd_start] << "'. The target may block dynamic-loader injection "
                 "or FragmentX initialization may have failed; it was stopped to avoid "
                 "silently running with another allocator.\n";
    return 3;
  }
  if (canonical_policy_path.empty()) {
    ::close(status_pipe[0]);
    status_pipe[0] = -1;
  }

  int status = 0;
  while (::waitpid(pid, &status, 0) < 0) {
    if (errno == EINTR) continue;
    std::perror("waitpid failed");
    if (status_pipe[0] >= 0) ::close(status_pipe[0]);
    return 1;
  }

  if (status_pipe[0] >= 0) {
    ::close(status_pipe[0]);
    status_pipe[0] = -1;
  }
  if (!canonical_policy_path.empty() && WIFEXITED(status) &&
      WEXITSTATUS(status) == 0) {
    bool policy_was_routed = false;
    std::ifstream policy_status_stream(policy_status_file.path);
    long reported_pid = 0;
    char policy_status = '\0';
    while (policy_status_stream >> reported_pid >> policy_status) {
      if (reported_pid == static_cast<long>(pid) && policy_status == 'P') {
        policy_was_routed = true;
        break;
      }
    }
    if (!policy_was_routed) {
      std::cerr << "FragmentX loaded the requested policy, but the target did not "
                   "route any successful allocations through a policy arena. "
                   "The policy may not match this executable or workload.\n";
      return 3;
    }
  }

  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  return 1;
#else
  std::cerr << "This platform has no native allocator replacement backend in this build.\n";
  return 3;
#endif
}

} // namespace cli
} // namespace fragmentx

