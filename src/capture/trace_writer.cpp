/// @file trace_writer.cpp
/// @brief Binary .fxtrace file writer.

#include <fragmentx/trace.hpp>
#include <cstring>
#include <cstdio>
#include <atomic>
#include <chrono>

#if defined(FRAGMENTX_PLATFORM_LINUX)
#  define PLATFORM_ID 0
#elif defined(FRAGMENTX_PLATFORM_MACOS)
#  define PLATFORM_ID 1
#elif defined(FRAGMENTX_PLATFORM_WINDOWS)
#  define PLATFORM_ID 2
#else
#  define PLATFORM_ID 0xFF
#endif

namespace fragmentx {

class FileTraceWriter final : public TraceWriter {
public:
  FileTraceWriter() = default;
  ~FileTraceWriter() override { if (file_) close(); }

  bool open(const std::string& path) override {
    bytes_written_ = 0;
    events_written_.store(0, std::memory_order_relaxed);
    healthy_ = true;
    summary_written_ = false;
    file_ = std::fopen(path.c_str(), "wb");
    if (!file_) return false;

    // Write header.
    TraceHeader hdr{};
    std::memcpy(hdr.magic, TRACE_MAGIC, 8);
    hdr.format_version    = TRACE_FORMAT_VERSION;
    hdr.pointer_size      = static_cast<uint8_t>(sizeof(void*));
    hdr.platform          = PLATFORM_ID;
#if defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)
    hdr.reserved[0]       = TRACE_HEADER_FLAG_STABLE_SITE_HASHES;
#endif

    // Timestamps.
    auto now = std::chrono::steady_clock::now();
    hdr.timestamp_base_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            now.time_since_epoch()).count());
    // Random session ID using XOR of pointer and time.
    hdr.session_id = hdr.timestamp_base_ns
                   ^ reinterpret_cast<uintptr_t>(&hdr);

    (void)write_raw(&hdr, sizeof(hdr));
    if (!healthy_.load(std::memory_order_relaxed)) {
      std::fclose(file_);
      file_ = nullptr;
      return false;
    }
    return true;
  }

  void write_alloc(const AllocPayload& p) override {
    write_record(TraceRecordType::Alloc, &p, sizeof(p));
  }

  void write_free(const FreePayload& p) override {
    write_record(TraceRecordType::Free, &p, sizeof(p));
  }

  void write_realloc(const ReallocPayload& p) override {
    write_record(TraceRecordType::Realloc, &p, sizeof(p));
  }

  void write_allocation_failure(const AllocationFailurePayload& p) override {
    write_record(TraceRecordType::AllocationFailure, &p, sizeof(p));
  }

  void write_capture_summary(const CaptureSummaryPayload& p) override {
    write_record(TraceRecordType::CaptureSummary, &p, sizeof(p));
    summary_written_ = true;
  }

  void flush() override {
    if (file_ && std::fflush(file_) != 0) healthy_ = false;
  }

  void close() override {
    if (!file_) return;
    if (!summary_written_) write_capture_summary(CaptureSummaryPayload{});
    // Write end-of-trace sentinel.
    TraceRecordHeader eof{};
    eof.type   = static_cast<uint8_t>(TraceRecordType::EndOfTrace);
    eof.length = 0;
    (void)write_raw(&eof, sizeof(eof));
    if (std::fflush(file_) != 0) healthy_ = false;
    if (std::fclose(file_) != 0) healthy_ = false;
    file_ = nullptr;
  }

  uint64_t bytes_written() const noexcept override {
    return bytes_written_.load(std::memory_order_relaxed);
  }

  uint64_t events_written() const noexcept override {
    return events_written_.load(std::memory_order_relaxed);
  }

  bool healthy() const noexcept override { return healthy_.load(std::memory_order_relaxed); }

private:
  bool write_raw(const void* data, std::size_t len) {
    const std::size_t written = file_ ? std::fwrite(data, 1, len, file_) : 0;
    bytes_written_.fetch_add(written, std::memory_order_relaxed);
    if (written != len) healthy_.store(false, std::memory_order_relaxed);
    return written == len;
  }

  void write_record(TraceRecordType type, const void* payload, std::size_t length) {
    if (length > UINT16_MAX) { healthy_.store(false, std::memory_order_relaxed); return; }
    TraceRecordHeader hdr{};
    hdr.type = static_cast<uint8_t>(type);
    hdr.length = static_cast<uint16_t>(length);
    const bool header_ok = write_raw(&hdr, sizeof(hdr));
    const bool payload_ok = write_raw(payload, length);
    if (header_ok && payload_ok && type != TraceRecordType::CaptureSummary)
      events_written_.fetch_add(1, std::memory_order_relaxed);
  }

  std::FILE*               file_          = nullptr;
  std::atomic<uint64_t>    bytes_written_{0};
  std::atomic<uint64_t>    events_written_{0};
  std::atomic<bool>        healthy_{true};
  bool                     summary_written_ = false;
};

TraceWriter* TraceWriter::create_file_writer() {
  return new FileTraceWriter{};
}

} // namespace fragmentx

