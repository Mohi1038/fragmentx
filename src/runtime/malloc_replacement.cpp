/// @file malloc_replacement.cpp
/// @brief Malloc-compatible runtime integration and allocator replacement layer.
///
/// Provides a drop-in malloc replacement for real applications via dynamic
/// interposition (ELF LD_PRELOAD on Linux, DYLD_INSERT_LIBRARIES on macOS).

#include <fragmentx/allocator.hpp>
#include <fragmentx/config.hpp>
#include <fragmentx/policy.hpp>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <new>

#if defined(__linux__) || defined(__APPLE__)
#  include <dlfcn.h>
#  include <unistd.h>
#endif

#if defined(__APPLE__)
#  include <malloc/malloc.h>
#endif

#if defined(__linux__)
#  include <malloc.h>
#endif

namespace {

// ─── Function Pointer Types for Underlying Libc Allocator ────────────────────

using MallocFn          = void* (*)(std::size_t);
using FreeFn            = void (*)(void*);
using CallocFn          = void* (*)(std::size_t, std::size_t);
using ReallocFn         = void* (*)(void*, std::size_t);
using PosixMemalignFn   = int (*)(void**, std::size_t, std::size_t);
using MemalignFn        = void* (*)(std::size_t, std::size_t);
using AlignedAllocFn    = void* (*)(std::size_t, std::size_t);
using VallocFn          = void* (*)(std::size_t);
using MallocUsableSizeFn = std::size_t (*)(void*);
#if defined(__APPLE__)
using MallocSizeFn      = std::size_t (*)(const void*);
#endif

static MallocFn          real_malloc          = nullptr;
static FreeFn            real_free            = nullptr;
static CallocFn          real_calloc          = nullptr;
static ReallocFn         real_realloc         = nullptr;
static PosixMemalignFn   real_posix_memalign  = nullptr;
static VallocFn          real_valloc          = nullptr;
#if defined(__linux__)
static MemalignFn        real_memalign        = nullptr;
static AlignedAllocFn    real_aligned_alloc   = nullptr;
static MallocUsableSizeFn real_malloc_usable_size = nullptr;
#elif defined(__APPLE__)
static MallocSizeFn      real_malloc_size     = nullptr;
#endif

// ─── Bootstrap Buffer for Early Allocations & Symbol Resolution ──────────────

constexpr std::size_t BOOTSTRAP_CAPACITY = 512 * 1024; // 512 KiB static buffer
alignas(alignof(std::max_align_t)) static unsigned char s_bootstrap_buffer[BOOTSTRAP_CAPACITY];
static std::atomic<std::size_t> s_bootstrap_used{0};

constexpr std::size_t BOOTSTRAP_MAGIC = 0x4658425354524150ULL; // "FXBSTRAP"

struct alignas(alignof(std::max_align_t)) BootstrapHeader {
  std::size_t magic;
  std::size_t requested_size;
  std::size_t allocated_size;
};

static bool is_bootstrap(const void* ptr) noexcept {
  const auto p = reinterpret_cast<uintptr_t>(ptr);
  const auto base = reinterpret_cast<uintptr_t>(s_bootstrap_buffer);
  return p >= base && p < base + BOOTSTRAP_CAPACITY;
}

static std::size_t bootstrap_usable_size(const void* ptr) noexcept {
  if (!is_bootstrap(ptr)) return 0;
  const auto* header = reinterpret_cast<const BootstrapHeader*>(
      static_cast<const unsigned char*>(ptr) - sizeof(BootstrapHeader));
  if (header->magic == BOOTSTRAP_MAGIC) {
    return header->allocated_size;
  }
  return 0;
}

static void* bootstrap_alloc(std::size_t size, std::size_t alignment = alignof(std::max_align_t)) noexcept {
  if (size == 0) size = 1;
  const std::size_t eff_align = std::max(alignment, alignof(std::max_align_t));
  const std::size_t header_size = sizeof(BootstrapHeader);

  // Align allocation request
  std::size_t current_used = s_bootstrap_used.load(std::memory_order_relaxed);
  while (true) {
    const uintptr_t base_addr = reinterpret_cast<uintptr_t>(s_bootstrap_buffer) + current_used;
    const uintptr_t payload_addr = (base_addr + header_size + eff_align - 1) & ~(eff_align - 1);
    const uintptr_t header_addr = payload_addr - header_size;
    const std::size_t new_used = (payload_addr + size) - reinterpret_cast<uintptr_t>(s_bootstrap_buffer);

    if (new_used > BOOTSTRAP_CAPACITY) {
      return nullptr; // Bootstrap buffer exhausted
    }

    if (s_bootstrap_used.compare_exchange_weak(current_used, new_used,
                                              std::memory_order_relaxed,
                                              std::memory_order_relaxed)) {
      auto* hdr = reinterpret_cast<BootstrapHeader*>(header_addr);
      hdr->magic = BOOTSTRAP_MAGIC;
      hdr->requested_size = size;
      hdr->allocated_size = size;
      return reinterpret_cast<void*>(payload_addr);
    }
  }
}

// ─── Runtime Lifecycle & State Machine ───────────────────────────────────────

enum class RuntimeState : int {
  Uninitialized = 0,
  Initializing  = 1,
  Ready         = 2,
  Failed        = 3
};

static std::atomic<int> g_runtime_state{static_cast<int>(RuntimeState::Uninitialized)};
alignas(alignof(fragmentx::Allocator)) static unsigned char g_allocator_storage[sizeof(fragmentx::Allocator)];
static fragmentx::Allocator* g_allocator = nullptr;

static __thread bool t_in_runtime = false;
static std::atomic<bool> g_resolving_libc{false};

static void resolve_libc_symbols() noexcept {
  bool expected = false;
  if (!g_resolving_libc.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
    return;
  }

#if defined(__linux__) || defined(__APPLE__)
  real_malloc = reinterpret_cast<MallocFn>(::dlsym(RTLD_NEXT, "malloc"));
  real_free = reinterpret_cast<FreeFn>(::dlsym(RTLD_NEXT, "free"));
  real_calloc = reinterpret_cast<CallocFn>(::dlsym(RTLD_NEXT, "calloc"));
  real_realloc = reinterpret_cast<ReallocFn>(::dlsym(RTLD_NEXT, "realloc"));
  real_posix_memalign = reinterpret_cast<PosixMemalignFn>(::dlsym(RTLD_NEXT, "posix_memalign"));
  real_valloc = reinterpret_cast<VallocFn>(::dlsym(RTLD_NEXT, "valloc"));
#endif

#if defined(__linux__)
  real_memalign = reinterpret_cast<MemalignFn>(::dlsym(RTLD_NEXT, "memalign"));
  real_aligned_alloc = reinterpret_cast<AlignedAllocFn>(::dlsym(RTLD_NEXT, "aligned_alloc"));
  real_malloc_usable_size = reinterpret_cast<MallocUsableSizeFn>(::dlsym(RTLD_NEXT, "malloc_usable_size"));
#elif defined(__APPLE__)
  real_malloc_size = reinterpret_cast<MallocSizeFn>(::dlsym(RTLD_NEXT, "malloc_size"));
#endif

  g_resolving_libc.store(false, std::memory_order_release);
}

static void print_runtime_summary() noexcept {
  if (!g_allocator) return;
  auto stats = g_allocator->statistics();
  std::fprintf(stderr, "\n=======================================================\n");
  std::fprintf(stderr, " FragmentX Native Allocator Runtime Summary\n");
  std::fprintf(stderr, "=======================================================\n");
  std::fprintf(stderr, " Active Policy:         %s\n",
               g_allocator->has_policy() ? g_allocator->active_policy_name().c_str() : "Default (Safe General-Purpose)");
  std::fprintf(stderr, " Total Allocations:     %llu\n", static_cast<unsigned long long>(stats.total_allocations));
  std::fprintf(stderr, " Total Deallocations:   %llu\n", static_cast<unsigned long long>(stats.total_deallocations));
  std::fprintf(stderr, " Live Allocations:      %llu\n",
               static_cast<unsigned long long>(stats.total_allocations >= stats.total_deallocations
                                               ? stats.total_allocations - stats.total_deallocations : 0));
  std::fprintf(stderr, " Live Requested Bytes:  %llu bytes\n", static_cast<unsigned long long>(stats.live_bytes));
  std::fprintf(stderr, " Live Reserved Bytes:   %llu bytes\n", static_cast<unsigned long long>(stats.reserved_bytes));
  std::fprintf(stderr, " Active Arenas:         %u\n", stats.active_arenas);
  std::fprintf(stderr, " Active Thread Caches:  %u\n", stats.active_thread_caches);
  std::fprintf(stderr, " Thread Cache Blocks:   %llu\n", static_cast<unsigned long long>(stats.thread_cache_blocks));
  std::fprintf(stderr, " Cache Hits:            %llu\n", static_cast<unsigned long long>(stats.cache_hits));
  std::fprintf(stderr, " Cache Misses:          %llu\n", static_cast<unsigned long long>(stats.cache_misses));
  std::fprintf(stderr, " Fallback Allocations:  %llu\n", static_cast<unsigned long long>(stats.fallback_allocations));
  std::fprintf(stderr, " Internal Slack:        %.2f%%\n", stats.internal_fragmentation_ratio * 100.0);
  std::fprintf(stderr, " Metadata Memory:       %llu bytes\n", static_cast<unsigned long long>(stats.metadata_bytes));
  std::fprintf(stderr, "=======================================================\n\n");
}

static void ensure_runtime_initialized() noexcept {
  int current = g_runtime_state.load(std::memory_order_acquire);
  if (current == static_cast<int>(RuntimeState::Ready) || current == static_cast<int>(RuntimeState::Failed)) {
    return;
  }

  int expected = static_cast<int>(RuntimeState::Uninitialized);
  if (!g_runtime_state.compare_exchange_strong(expected, static_cast<int>(RuntimeState::Initializing),
                                               std::memory_order_acq_rel)) {
    // Another thread is currently initializing; yield until complete
    while (g_runtime_state.load(std::memory_order_acquire) == static_cast<int>(RuntimeState::Initializing)) {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
      __builtin_ia32_pause();
#elif defined(__aarch64__)
      asm volatile("yield");
#endif
    }
    return;
  }

  // First, resolve libc symbols so we have real_free / real_malloc available
  resolve_libc_symbols();

  fragmentx::Config config;
  config.fallback_to_system = true;

  const char* policy_env = std::getenv("FRAGMENTX_POLICY");
  const bool policy_requested = (policy_env && policy_env[0] != '\0');
  if (policy_requested) {
    config.policy_path = policy_env;
  }

  try {
    g_allocator = ::new (static_cast<void*>(g_allocator_storage)) fragmentx::Allocator(config);
    if (policy_requested) {
      if (!g_allocator->has_policy()) {
        std::fprintf(stderr, "FragmentX Error: Requested policy '%s' failed to load or validate.\n", policy_env);
        std::fprintf(stderr, "Refusing silent fallback. Terminating.\n");
        g_runtime_state.store(static_cast<int>(RuntimeState::Failed), std::memory_order_release);
        std::abort();
      }
    }
    g_runtime_state.store(static_cast<int>(RuntimeState::Ready), std::memory_order_release);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FragmentX Initialization Exception: %s\n", e.what());
    g_runtime_state.store(static_cast<int>(RuntimeState::Failed), std::memory_order_release);
    std::abort();
  } catch (...) {
    std::fprintf(stderr, "FragmentX Initialization: Unknown fatal error\n");
    g_runtime_state.store(static_cast<int>(RuntimeState::Failed), std::memory_order_release);
    std::abort();
  }
}

__attribute__((destructor))
static void runtime_destructor() noexcept {
  const char* summary_env = std::getenv("FRAGMENTX_SUMMARY");
  if (summary_env && summary_env[0] != '\0' && summary_env[0] != '0') {
    print_runtime_summary();
  }
}

} // namespace

// ─── Public Malloc-Compatible Allocation Implementations ─────────────────────

extern "C" {

void* fragmentx_malloc(std::size_t size) noexcept {
  if (t_in_runtime || g_runtime_state.load(std::memory_order_relaxed) != static_cast<int>(RuntimeState::Ready)) {
    ensure_runtime_initialized();
    if (g_runtime_state.load(std::memory_order_acquire) != static_cast<int>(RuntimeState::Ready)) {
      return bootstrap_alloc(size);
    }
  }

  t_in_runtime = true;
  void* ptr = g_allocator->allocate(size);
  t_in_runtime = false;

  if (!ptr) {
    errno = ENOMEM;
  }
  return ptr;
}

void fragmentx_free(void* ptr) noexcept {
  if (!ptr) return;
  if (is_bootstrap(ptr)) return;

  if (g_runtime_state.load(std::memory_order_acquire) == static_cast<int>(RuntimeState::Ready) && g_allocator) {
    t_in_runtime = true;
    const bool reclaimed = g_allocator->deallocate_if_owned(ptr);
    t_in_runtime = false;
    if (reclaimed) return;
  }

  // Not owned by FragmentX: forward to real libc free
  if (!real_free) resolve_libc_symbols();
  if (real_free) {
    real_free(ptr);
  }
}

void* fragmentx_calloc(std::size_t nmemb, std::size_t size) noexcept {
  if (nmemb != 0 && size > SIZE_MAX / nmemb) {
    errno = ENOMEM;
    return nullptr;
  }
  const std::size_t total = nmemb * size;
  void* ptr = fragmentx_malloc(total);
  if (ptr) {
    std::memset(ptr, 0, total);
  }
  return ptr;
}

void* fragmentx_realloc(void* ptr, std::size_t new_size) noexcept {
  if (!ptr) return fragmentx_malloc(new_size);
  if (new_size == 0) {
    fragmentx_free(ptr);
    return nullptr;
  }

  if (is_bootstrap(ptr)) {
    void* new_ptr = fragmentx_malloc(new_size);
    if (!new_ptr) return nullptr;
    const std::size_t old_size = bootstrap_usable_size(ptr);
    std::memcpy(new_ptr, ptr, std::min(old_size, new_size));
    return new_ptr;
  }

  if (g_runtime_state.load(std::memory_order_acquire) == static_cast<int>(RuntimeState::Ready) && g_allocator) {
    if (g_allocator->owns(ptr)) {
      t_in_runtime = true;
      void* new_ptr = g_allocator->reallocate(ptr, new_size);
      t_in_runtime = false;
      if (!new_ptr) errno = ENOMEM;
      return new_ptr;
    }
  }

  // Foreign pointer: delegate to real libc realloc
  if (!real_realloc) resolve_libc_symbols();
  if (real_realloc) {
    return real_realloc(ptr, new_size);
  }
  return nullptr;
}

void* fragmentx_reallocarray(void* ptr, std::size_t nmemb, std::size_t size) noexcept {
  if (nmemb != 0 && size > SIZE_MAX / nmemb) {
    errno = ENOMEM;
    return nullptr;
  }
  return fragmentx_realloc(ptr, nmemb * size);
}

void* fragmentx_memalign(std::size_t alignment, std::size_t size) noexcept {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
    errno = EINVAL;
    return nullptr;
  }

  if (t_in_runtime || g_runtime_state.load(std::memory_order_relaxed) != static_cast<int>(RuntimeState::Ready)) {
    ensure_runtime_initialized();
    if (g_runtime_state.load(std::memory_order_acquire) != static_cast<int>(RuntimeState::Ready)) {
      return bootstrap_alloc(size, alignment);
    }
  }

  t_in_runtime = true;
  void* ptr = g_allocator->allocate(size, alignment);
  t_in_runtime = false;

  if (!ptr) {
    errno = ENOMEM;
  }
  return ptr;
}

void* fragmentx_aligned_alloc(std::size_t alignment, std::size_t size) noexcept {
  // C11 standard requirement: size must be an integral multiple of alignment
  if (alignment == 0 || (alignment & (alignment - 1)) != 0 || (size % alignment) != 0) {
    errno = EINVAL;
    return nullptr;
  }
  return fragmentx_memalign(alignment, size);
}

int fragmentx_posix_memalign(void** memptr, std::size_t alignment, std::size_t size) noexcept {
  if (!memptr) return EINVAL;
  // POSIX requirement: alignment must be a power of two multiple of sizeof(void*)
  if (alignment < sizeof(void*) || (alignment & (alignment - 1)) != 0) {
    return EINVAL;
  }
  void* ptr = fragmentx_memalign(alignment, size);
  if (!ptr && size != 0) {
    return ENOMEM;
  }
  *memptr = ptr;
  return 0;
}

void* fragmentx_valloc(std::size_t size) noexcept {
  long ps = ::sysconf(_SC_PAGESIZE);
  if (ps <= 0) ps = 4096;
  return fragmentx_memalign(static_cast<std::size_t>(ps), size);
}

void* fragmentx_pvalloc(std::size_t size) noexcept {
  long ps = ::sysconf(_SC_PAGESIZE);
  if (ps <= 0) ps = 4096;
  const std::size_t page_size = static_cast<std::size_t>(ps);
  const std::size_t rounded = (size + page_size - 1) & ~(page_size - 1);
  return fragmentx_memalign(page_size, rounded);
}

std::size_t fragmentx_malloc_usable_size(void* ptr) noexcept {
  if (!ptr) return 0;
  if (is_bootstrap(ptr)) return bootstrap_usable_size(ptr);
  if (g_runtime_state.load(std::memory_order_acquire) == static_cast<int>(RuntimeState::Ready) && g_allocator) {
    std::size_t sz = g_allocator->usable_size(ptr);
    if (sz > 0) return sz;
  }
#if defined(__linux__)
  if (!real_malloc_usable_size) resolve_libc_symbols();
  if (real_malloc_usable_size) {
    return real_malloc_usable_size(ptr);
  }
#elif defined(__APPLE__)
  if (!real_malloc_size) resolve_libc_symbols();
  if (real_malloc_size) {
    return real_malloc_size(ptr);
  }
#endif
  return 0;
}

#if defined(__APPLE__)
std::size_t fragmentx_malloc_size(const void* ptr) noexcept {
  if (!ptr) return 0;
  if (is_bootstrap(ptr)) return bootstrap_usable_size(ptr);
  if (g_runtime_state.load(std::memory_order_acquire) == static_cast<int>(RuntimeState::Ready) && g_allocator) {
    std::size_t sz = g_allocator->usable_size(ptr);
    if (sz > 0) return sz;
  }
  if (!real_malloc_size) resolve_libc_symbols();
  if (real_malloc_size) {
    return real_malloc_size(ptr);
  }
  return 0;
}
#endif

// ─── Standard C / POSIX Symbol Definitions (Linux ELF / Default) ─────────────

#if defined(__linux__) || !defined(__APPLE__)

void* malloc(std::size_t size) noexcept { return fragmentx_malloc(size); }
void free(void* ptr) noexcept { fragmentx_free(ptr); }
void* calloc(std::size_t nmemb, std::size_t size) noexcept { return fragmentx_calloc(nmemb, size); }
void* realloc(void* ptr, std::size_t size) noexcept { return fragmentx_realloc(ptr, size); }
void* reallocarray(void* ptr, std::size_t nmemb, std::size_t size) noexcept { return fragmentx_reallocarray(ptr, nmemb, size); }
void* memalign(std::size_t alignment, std::size_t size) noexcept { return fragmentx_memalign(alignment, size); }
void* aligned_alloc(std::size_t alignment, std::size_t size) noexcept { return fragmentx_aligned_alloc(alignment, size); }
int posix_memalign(void** memptr, std::size_t alignment, std::size_t size) noexcept { return fragmentx_posix_memalign(memptr, alignment, size); }
void* valloc(std::size_t size) noexcept { return fragmentx_valloc(size); }
void* pvalloc(std::size_t size) noexcept { return fragmentx_pvalloc(size); }
std::size_t malloc_usable_size(void* ptr) noexcept { return fragmentx_malloc_usable_size(ptr); }

// Glibc internal symbol aliases
#if defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wmissing-attributes"
#endif
void* __libc_malloc(std::size_t size) noexcept __attribute__((alias("malloc")));
void __libc_free(void* ptr) noexcept __attribute__((alias("free")));
void* __libc_calloc(std::size_t nmemb, std::size_t size) noexcept __attribute__((alias("calloc")));
void* __libc_realloc(void* ptr, std::size_t size) noexcept __attribute__((alias("realloc")));
void* __libc_memalign(std::size_t alignment, std::size_t size) noexcept __attribute__((alias("memalign")));
void* __libc_valloc(std::size_t size) noexcept __attribute__((alias("valloc")));
void* __libc_pvalloc(std::size_t size) noexcept __attribute__((alias("pvalloc")));
#if defined(__GNUC__)
#  pragma GCC diagnostic pop
#endif

#endif

// ─── macOS DYLD Dynamic Interposition Section ────────────────────────────────

#if defined(__APPLE__)

#define FRAGMENTX_DYLD_INTERPOSE(replacement, replacee) \
  __attribute__((used)) static struct { const void* replacement; const void* replacee; } \
  interpose_##replacee __attribute__((section("__DATA,__interpose"))) = { \
    reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(&replacement)), \
    reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(&replacee)) }

FRAGMENTX_DYLD_INTERPOSE(fragmentx_malloc, malloc);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_free, free);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_calloc, calloc);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_realloc, realloc);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_posix_memalign, posix_memalign);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_aligned_alloc, aligned_alloc);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_valloc, valloc);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_malloc_size, malloc_size);

#endif

} // extern "C"
