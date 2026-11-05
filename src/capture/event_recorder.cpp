/// @file event_recorder.cpp
/// @brief MPSC ring buffer for captured allocation events.

#include "event_recorder.hpp"
#include <cstring>
#include <thread>
#include <chrono>

namespace fragmentx::capture {

EventRecorder::EventRecorder(uint32_t capacity, std::string output_path)
    : capacity_(capacity), mask_(capacity - 1), output_path_(std::move(output_path)) {
  assert(capacity >= 2 && (capacity & (capacity - 1)) == 0);
  buffer_.resize(capacity_);
  for (uint32_t i = 0; i < capacity_; ++i)
    buffer_[i].sequence.store(i, std::memory_order_relaxed);
  writer_ = std::unique_ptr<TraceWriter>(TraceWriter::create_file_writer());
}

bool EventRecorder::start() {
  if (!writer_->open(output_path_)) return false;
  running_.store(true, std::memory_order_release);
  drain_thread_ = std::thread([this] { drain_loop(); });
  return true;
}

void EventRecorder::stop() {
  running_.store(false, std::memory_order_release);
  if (drain_thread_.joinable()) drain_thread_.join();
  writer_->flush();
  writer_->write_capture_summary(CaptureSummaryPayload{
      dropped_.load(std::memory_order_relaxed), writer_->healthy() ? 0U : 1U});
  writer_->close();
}

void EventRecorder::record_alloc(const AllocPayload& p) noexcept {
  (void)enqueue(SlotType::Alloc, &p, sizeof(p));
}
void EventRecorder::record_free(const FreePayload& p) noexcept {
  (void)enqueue(SlotType::Free, &p, sizeof(p));
}
void EventRecorder::record_realloc(const ReallocPayload& p) noexcept {
  (void)enqueue(SlotType::Realloc, &p, sizeof(p));
}
void EventRecorder::record_failure(const AllocationFailurePayload& p) noexcept {
  (void)enqueue(SlotType::AllocationFailure, &p, sizeof(p));
}

uint64_t EventRecorder::enqueue(SlotType type, const void* payload, std::size_t size) noexcept {
  if (!running_.load(std::memory_order_relaxed)) return UINT64_MAX;
  uint64_t seq = 0;
  if (!reserve_sequence(seq)) {
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return UINT64_MAX;
  }
  Slot& slot = buffer_[static_cast<uint32_t>(seq & mask_)];
  // Capacity was reserved before this access. A prior producer may still be
  // publishing the previous ring generation; wait without touching its slot.
  while (slot.sequence.load(std::memory_order_acquire) != seq)
    std::this_thread::yield();
  slot.type = type;
  switch (type) {
    case SlotType::Alloc: std::memcpy(&slot.alloc, payload, size); break;
    case SlotType::Free: std::memcpy(&slot.free, payload, size); break;
    case SlotType::Realloc: std::memcpy(&slot.realloc, payload, size); break;
    case SlotType::AllocationFailure: std::memcpy(&slot.failure, payload, size); break;
    case SlotType::Dropped: return UINT64_MAX;
  }
  slot.sequence.store(seq + 1, std::memory_order_release);
  return seq;
}

bool EventRecorder::reserve_sequence(uint64_t& sequence) noexcept {
  uint64_t current = write_seq_.load(std::memory_order_relaxed);
  while (true) {
    const uint64_t consumed = read_seq_.load(std::memory_order_acquire);
    if (current - consumed >= capacity_) return false;
    if (write_seq_.compare_exchange_weak(current, current + 1,
          std::memory_order_relaxed, std::memory_order_relaxed)) {
      sequence = current;
      return true;
    }
  }
}

void EventRecorder::drain_loop() {
  while (running_.load(std::memory_order_acquire) || has_pending()) {
    drain_once();
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  drain_once();
}

bool EventRecorder::has_pending() const noexcept {
  return read_seq_.load(std::memory_order_relaxed) < write_seq_.load(std::memory_order_relaxed);
}

void EventRecorder::drain_once() {
  while (true) {
    const uint64_t seq = read_seq_.load(std::memory_order_relaxed);
    Slot& slot = buffer_[static_cast<uint32_t>(seq & mask_)];
    if (slot.sequence.load(std::memory_order_acquire) != seq + 1) break;
    // Copy the discriminator before releasing the slot. A producer may reuse
    // it immediately after the release store below.
    const SlotType type = slot.type;
    switch (type) {
      case SlotType::Alloc: writer_->write_alloc(slot.alloc); break;
      case SlotType::Free: writer_->write_free(slot.free); break;
      case SlotType::Realloc: writer_->write_realloc(slot.realloc); break;
      case SlotType::AllocationFailure: writer_->write_allocation_failure(slot.failure); break;
      case SlotType::Dropped: break;
    }
    slot.sequence.store(seq + capacity_, std::memory_order_release);
    read_seq_.store(seq + 1, std::memory_order_release);
    if (type != SlotType::Dropped) {
      recorded_.fetch_add(1, std::memory_order_relaxed);
      switch (type) {
        case SlotType::Alloc: allocations_.fetch_add(1, std::memory_order_relaxed); break;
        case SlotType::Free: frees_.fetch_add(1, std::memory_order_relaxed); break;
        case SlotType::Realloc: reallocations_.fetch_add(1, std::memory_order_relaxed); break;
        case SlotType::AllocationFailure: failures_.fetch_add(1, std::memory_order_relaxed); break;
        case SlotType::Dropped: break;
      }
    }
  }
}

} // namespace fragmentx::capture
