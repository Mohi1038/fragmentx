/// @file capture_session.cpp
/// @brief CaptureSession implementation.

#include <fragmentx/capture.hpp>
#include <fragmentx/config.hpp>
#include "event_recorder.hpp"
#include <atomic>
#include <chrono>
#include <memory>
#include <cstdio>
#include <mutex>

namespace fragmentx {

struct CaptureSession::Impl {
  Config config;
  std::unique_ptr<capture::EventRecorder> recorder;
  std::atomic<bool> active{false};
  CaptureStatistics stats;
  mutable std::mutex stats_mutex;
  std::chrono::steady_clock::time_point start_time;
};

CaptureSession::CaptureSession(const Config& config) {
  impl_ = new Impl{};
  impl_->config = config;
}

CaptureSession::~CaptureSession() {
  if (impl_->active.load()) stop();
  delete impl_;
}

bool CaptureSession::start() {
  std::lock_guard<std::mutex> lock(impl_->stats_mutex);
  if (impl_->active.load()) return false;
  impl_->stats = CaptureStatistics{};

  impl_->recorder = std::make_unique<capture::EventRecorder>(
      impl_->config.capture_ring_buffer_capacity,
      impl_->config.capture_output_path);

  if (!impl_->recorder->start()) {
    return false;
  }
  if (!capture::set_global_recorder(impl_->recorder.get())) {
    impl_->recorder->stop();
    return false;
  }

  impl_->start_time = std::chrono::steady_clock::now();
  impl_->active.store(true, std::memory_order_release);
  return true;
}

void CaptureSession::stop() {
  std::lock_guard<std::mutex> lock(impl_->stats_mutex);
  if (!impl_->active.load()) return;
  impl_->active.store(false, std::memory_order_release);

  (void)capture::set_global_recorder(nullptr);

  if (impl_->recorder) {
    impl_->recorder->stop();
    auto end = std::chrono::steady_clock::now();
    impl_->stats.alloc_events_recorded = impl_->recorder->allocation_count();
    impl_->stats.free_events_recorded = impl_->recorder->free_count();
    impl_->stats.realloc_events_recorded = impl_->recorder->realloc_count();
    impl_->stats.allocation_failures = impl_->recorder->failure_count();
    impl_->stats.events_dropped = impl_->recorder->dropped_count();
    impl_->stats.trace_bytes_written = impl_->recorder->bytes_written();
    impl_->stats.trace_write_failures = impl_->recorder->write_failed() ? 1 : 0;
    impl_->stats.capture_duration_ms    =
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            end - impl_->start_time).count());
  }
}

bool CaptureSession::is_active() const noexcept {
  return impl_->active.load(std::memory_order_acquire);
}

CaptureStatistics CaptureSession::statistics() const noexcept {
  std::lock_guard<std::mutex> lock(impl_->stats_mutex);
  if (impl_->recorder) {
    impl_->stats.alloc_events_recorded = impl_->recorder->allocation_count();
    impl_->stats.free_events_recorded = impl_->recorder->free_count();
    impl_->stats.realloc_events_recorded = impl_->recorder->realloc_count();
    impl_->stats.allocation_failures = impl_->recorder->failure_count();
    impl_->stats.events_dropped = impl_->recorder->dropped_count();
    impl_->stats.trace_bytes_written = impl_->recorder->bytes_written();
    impl_->stats.trace_write_failures = impl_->recorder->write_failed() ? 1 : 0;
  }
  return impl_->stats;
}

double CaptureSession::overhead_estimate_ns() const noexcept {
  // Static planning estimate, not measured on the current machine.
  return 25.0;
}

void CaptureSession::on_buffer_pressure(double /*threshold*/,
                                        std::function<void()> /*callback*/) {
  // TODO: implement pressure callback in EventRecorder.
}

} // namespace fragmentx

