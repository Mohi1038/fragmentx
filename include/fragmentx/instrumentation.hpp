#pragma once

/// @file instrumentation.hpp
/// @brief Source-level allocation wrappers for capture when loader injection
///        is blocked or unavailable.

#include <fragmentx/capture.hpp>

#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <thread>

#if defined(_WIN32)
#  include <malloc.h>
#elif defined(__APPLE__)
#  include <malloc/malloc.h>
#elif defined(__linux__)
#  include <malloc.h>
#endif

namespace fragmentx::capture {
namespace detail {
inline uint64_t current_thread_key() noexcept {
  return static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
}
inline std::size_t usable_size(void* ptr) noexcept {
  if (!ptr) return 0;
#if defined(_WIN32)
  const auto n = ::_msize(ptr);
  return n > 0 ? static_cast<std::size_t>(n) : 0;
#elif defined(__APPLE__)
  return ::malloc_size(ptr);
#elif defined(__linux__)
  return ::malloc_usable_size(ptr);
#else
  return 0;
#endif
}
inline uint64_t caller_site(const void* address) noexcept {
  return site_hash_from_address(address);
}
} // namespace detail

/// Allocate and capture one successful or failed malloc-style operation.
inline void* instrumented_malloc(std::size_t size) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  const uint64_t site = detail::caller_site(__builtin_return_address(0));
#else
  const uint64_t site = 0;
#endif
  void* ptr = std::malloc(size);
  hook_alloc(ptr, size, site, detail::current_thread_key());
  return ptr;
}

inline void* instrumented_calloc(std::size_t count, std::size_t size) noexcept {
  if (count && size > std::numeric_limits<std::size_t>::max() / count) return nullptr;
  const std::size_t requested = count * size;
#if defined(__GNUC__) || defined(__clang__)
  const uint64_t site = detail::caller_site(__builtin_return_address(0));
#else
  const uint64_t site = 0;
#endif
  void* ptr = std::calloc(count, size);
  hook_alloc(ptr, requested, site, detail::current_thread_key());
  return ptr;
}

inline void* instrumented_aligned_alloc(std::size_t alignment, std::size_t size) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  const uint64_t site = detail::caller_site(__builtin_return_address(0));
#else
  const uint64_t site = 0;
#endif
  void* ptr = nullptr;
  if (alignment && (alignment & (alignment - 1)) == 0 && alignment % sizeof(void*) == 0) {
#if defined(_WIN32)
    ptr = ::_aligned_malloc(size ? size : 1, alignment);
#else
    if (::posix_memalign(&ptr, alignment, size ? size : 1) != 0) ptr = nullptr;
#endif
  }
  hook_alloc(ptr, size, site, detail::current_thread_key(), 0, alignment);
  return ptr;
}

inline void instrumented_free(void* ptr) noexcept {
  if (!ptr) return;
  hook_free(ptr, detail::current_thread_key());
  std::free(ptr);
}

inline void instrumented_aligned_free(void* ptr) noexcept {
  if (!ptr) return;
  hook_free(ptr, detail::current_thread_key());
#if defined(_WIN32)
  ::_aligned_free(ptr);
#else
  std::free(ptr);
#endif
}

inline void* instrumented_realloc(void* ptr, std::size_t size) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  const uint64_t site = detail::caller_site(__builtin_return_address(0));
#else
  const uint64_t site = 0;
#endif
  const uint64_t thread = detail::current_thread_key();
  const std::size_t old_size = detail::usable_size(ptr);
  const bool had_old = ptr != nullptr;
  const uintptr_t old_address = reinterpret_cast<uintptr_t>(ptr);
  if (ptr && size == 0) {
    std::free(ptr);
    hook_realloc_addresses(old_address, 0, old_size, 0,
                           alignof(std::max_align_t), site, thread, 0, true);
    return nullptr;
  }
  void* replacement = std::realloc(ptr, size);
  const uintptr_t new_address = reinterpret_cast<uintptr_t>(replacement);
  hook_realloc_addresses(old_address, new_address, old_size, size,
                         alignof(std::max_align_t), site, thread, 0,
                         replacement != nullptr && had_old);
  return replacement;
}

} // namespace fragmentx::capture
