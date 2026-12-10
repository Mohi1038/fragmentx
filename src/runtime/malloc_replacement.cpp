/// @file malloc_replacement.cpp
/// @brief Malloc-compatible runtime integration and allocator replacement layer.
///
/// Provides a drop-in malloc replacement for real applications via dynamic
/// interposition (ELF LD_PRELOAD on Linux, DYLD_INSERT_LIBRARIES on macOS).
///
/// Design notes:
///  - On Linux the bootstrap buffer and dlsym(RTLD_NEXT) provide the pre-init
///    fallback allocator.  dlsym may internally call calloc before our libc
///    pointers are resolved; the calloc/bootstrap path handles this.
///
///  - On macOS we MUST NOT call dlsym for free()-family symbols.  DYLD_INSERT_
///    LIBRARIES routes every free() through our code before TLS is set up, so
///    any TLS access in the pre-init path causes another allocation → infinite
///    recursion → stack overflow. Instead we use the malloc-zone API directly:
///    malloc_zone_from_ptr / malloc_default_zone. This avoids symbol lookup
///    through RTLD_NEXT; these APIs are not claimed to be async-signal-safe.
///
///  - t_in_runtime is __thread (TLS).  On macOS it must only be read/written
///    when we know TLS is ready, i.e. after g_runtime_state reaches Ready.  In
///    the pre-init fast paths we use g_resolving_libc (an atomic) instead.

#include <fragmentx/allocator.hpp>
#include <fragmentx/capture.hpp>
#include <fragmentx/config.hpp>
#include <fragmentx/policy.hpp>

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <new>

#if defined(__linux__) || defined(__APPLE__)
#  include <dlfcn.h>
#  include <fcntl.h>
#  include <unistd.h>
#endif

#if defined(__APPLE__)
#  include <malloc/malloc.h>
#endif

#if defined(__linux__)
#  include <malloc.h>
#  include <sys/syscall.h>
#endif

namespace {

// ─── Bootstrap Buffer ─────────────────────────────────────────────────────────
// Used for allocations that arrive before the FragmentX runtime is ready
// (early dyld / dlsym bootstrap).  Never freed.

constexpr std::size_t BOOTSTRAP_CAPACITY = 8 * 1024 * 1024; // 8 MiB
alignas(alignof(std::max_align_t)) static unsigned char s_bootstrap_buffer[BOOTSTRAP_CAPACITY];
static std::atomic<std::size_t> s_bootstrap_used{0};

constexpr std::size_t BOOTSTRAP_MAGIC = 0x4658425354524150ULL; // "FXBSTRAP"

struct alignas(alignof(std::max_align_t)) BootstrapHeader {
  std::size_t magic;
  std::size_t requested_size;
  std::size_t allocated_size;
};

static bool is_bootstrap(const void* ptr) noexcept {
  const auto p    = reinterpret_cast<uintptr_t>(ptr);
  const auto base = reinterpret_cast<uintptr_t>(s_bootstrap_buffer);
  return p >= base && p < base + BOOTSTRAP_CAPACITY;
}

static std::size_t bootstrap_usable_size(const void* ptr) noexcept {
  if (!is_bootstrap(ptr)) return 0;
  const auto* hdr = reinterpret_cast<const BootstrapHeader*>(
      static_cast<const unsigned char*>(ptr) - sizeof(BootstrapHeader));
  return (hdr->magic == BOOTSTRAP_MAGIC) ? hdr->allocated_size : 0;
}

static void* bootstrap_alloc(std::size_t size,
                              std::size_t alignment = alignof(std::max_align_t)) noexcept {
  if (size == 0) size = 1;
  const std::size_t eff_align  = std::max(alignment, alignof(std::max_align_t));
  const std::size_t header_sz  = sizeof(BootstrapHeader);

  std::size_t cur = s_bootstrap_used.load(std::memory_order_relaxed);
  while (true) {
    const uintptr_t base_addr    = reinterpret_cast<uintptr_t>(s_bootstrap_buffer) + cur;
    const uintptr_t payload_addr = (base_addr + header_sz + eff_align - 1) & ~(eff_align - 1);
    const uintptr_t hdr_addr     = payload_addr - header_sz;
    const std::size_t new_used   = (payload_addr + size) -
                                   reinterpret_cast<uintptr_t>(s_bootstrap_buffer);
    if (new_used > BOOTSTRAP_CAPACITY) return nullptr;

    if (s_bootstrap_used.compare_exchange_weak(cur, new_used,
                                               std::memory_order_relaxed,
                                               std::memory_order_relaxed)) {
      auto* hdr = reinterpret_cast<BootstrapHeader*>(hdr_addr);
      hdr->magic          = BOOTSTRAP_MAGIC;
      hdr->requested_size = size;
      hdr->allocated_size = size;
      return reinterpret_cast<void*>(payload_addr);
    }
  }
}

// ─── Platform-native libc fallback ───────────────────────────────────────────
// On macOS we always call through the malloc-zone API so we never need to
// invoke dlsym for free() (which would itself call malloc and stack-overflow).
// On Linux we use dlsym(RTLD_NEXT) once, protected by g_resolving_libc.

#if defined(__linux__)
using MallocFn           = void* (*)(std::size_t);
using FreeFn             = void (*)(void*);
using ReallocFn          = void* (*)(void*, std::size_t);
using PosixMemalignFn    = int (*)(void**, std::size_t, std::size_t);
using MemalignFn         = void* (*)(std::size_t, std::size_t);
using AlignedAllocFn     = void* (*)(std::size_t, std::size_t);
using VallocFn           = void* (*)(std::size_t);
using MallocUsableSizeFn = std::size_t (*)(void*);

static std::atomic<MallocFn>            real_malloc{nullptr};
static std::atomic<FreeFn>              real_free{nullptr};
static std::atomic<ReallocFn>           real_realloc{nullptr};
static std::atomic<PosixMemalignFn>     real_posix_memalign{nullptr};
static std::atomic<MemalignFn>          real_memalign{nullptr};
static std::atomic<AlignedAllocFn>      real_aligned_alloc{nullptr};
static std::atomic<VallocFn>            real_valloc{nullptr};
static std::atomic<MallocUsableSizeFn>  real_malloc_usable_size{nullptr};
#endif // __linux__

#if defined(__linux__)
static std::atomic<bool> g_resolving_libc{false};
static std::atomic<uint64_t> g_resolver_tid{0};
#endif

static void resolve_libc_symbols() noexcept {
#if defined(__linux__)
  if (real_malloc.load(std::memory_order_acquire) &&
      real_free.load(std::memory_order_acquire)) return;
  const uint64_t tid = static_cast<uint64_t>(::syscall(SYS_gettid));
  bool expected = false;
  if (!g_resolving_libc.compare_exchange_strong(expected, true,
                                                std::memory_order_acq_rel)) {
    if (g_resolver_tid.load(std::memory_order_acquire) == tid) return;
    while (g_resolving_libc.load(std::memory_order_acquire)) {
#if defined(__aarch64__)
      asm volatile("yield");
#elif defined(__x86_64__) || defined(__i386__)
      __builtin_ia32_pause();
#endif
    }
    return;
  }
  g_resolver_tid.store(tid, std::memory_order_release);
  real_malloc.store(reinterpret_cast<MallocFn>(::dlsym(RTLD_NEXT, "malloc")), std::memory_order_release);
  real_free.store(reinterpret_cast<FreeFn>(::dlsym(RTLD_NEXT, "free")), std::memory_order_release);
  real_realloc.store(reinterpret_cast<ReallocFn>(::dlsym(RTLD_NEXT, "realloc")), std::memory_order_release);
  real_posix_memalign.store(reinterpret_cast<PosixMemalignFn>(::dlsym(RTLD_NEXT, "posix_memalign")), std::memory_order_release);
  real_memalign.store(reinterpret_cast<MemalignFn>(::dlsym(RTLD_NEXT, "memalign")), std::memory_order_release);
  real_aligned_alloc.store(reinterpret_cast<AlignedAllocFn>(::dlsym(RTLD_NEXT, "aligned_alloc")), std::memory_order_release);
  real_valloc.store(reinterpret_cast<VallocFn>(::dlsym(RTLD_NEXT, "valloc")), std::memory_order_release);
  real_malloc_usable_size.store(reinterpret_cast<MallocUsableSizeFn>(
      ::dlsym(RTLD_NEXT, "malloc_usable_size")), std::memory_order_release);
  g_resolver_tid.store(0, std::memory_order_release);
  g_resolving_libc.store(false, std::memory_order_release);
#endif
}

// System allocator helpers — always safe to call, no TLS, no dlsym on macOS.
static void* sys_malloc(std::size_t size) noexcept {
#if defined(__APPLE__)
  malloc_zone_t* z = ::malloc_default_zone();
  return (z && z->malloc) ? z->malloc(z, size) : nullptr;
#elif defined(__linux__)
  auto fn = real_malloc.load(std::memory_order_acquire);
  if (!fn) { resolve_libc_symbols(); fn = real_malloc.load(std::memory_order_acquire); }
  return fn ? fn(size) : nullptr;
#else
  return nullptr;
#endif
}

static void sys_free(void* ptr) noexcept {
  if (!ptr) return;
#if defined(__APPLE__)
  malloc_zone_t* z = ::malloc_zone_from_ptr(ptr);
  if (z && z->free) z->free(z, ptr);
#elif defined(__linux__)
  auto fn = real_free.load(std::memory_order_acquire);
  if (!fn) { resolve_libc_symbols(); fn = real_free.load(std::memory_order_acquire); }
  if (fn) fn(ptr);
#endif
}

static void* sys_realloc(void* ptr, std::size_t size) noexcept {
#if defined(__APPLE__)
  malloc_zone_t* z = ptr ? ::malloc_zone_from_ptr(ptr) : ::malloc_default_zone();
  return (z && z->realloc) ? z->realloc(z, ptr, size) : nullptr;
#elif defined(__linux__)
  auto fn = real_realloc.load(std::memory_order_acquire);
  if (!fn) { resolve_libc_symbols(); fn = real_realloc.load(std::memory_order_acquire); }
  return fn ? fn(ptr, size) : nullptr;
#else
  return nullptr;
#endif
}

static std::size_t sys_usable_size(const void* ptr) noexcept {
#if defined(__APPLE__)
  if (!ptr) return 0;
  malloc_zone_t* z = ::malloc_zone_from_ptr(ptr);
  return (z && z->size) ? z->size(z, ptr) : 0;
#elif defined(__linux__)
  auto fn = real_malloc_usable_size.load(std::memory_order_acquire);
  if (!fn) { resolve_libc_symbols(); fn = real_malloc_usable_size.load(std::memory_order_acquire); }
  return fn ? fn(const_cast<void*>(ptr)) : 0;
#else
  return 0;
#endif
}

// ─── Runtime lifecycle ────────────────────────────────────────────────────────

enum class RuntimeState : int {
  Uninitialized = 0,
  Initializing  = 1,
  Ready         = 2,
  Failed        = 3
};

static std::atomic<int> g_runtime_state{static_cast<int>(RuntimeState::Uninitialized)};
alignas(alignof(fragmentx::Allocator))
static unsigned char g_allocator_storage[sizeof(fragmentx::Allocator)];
static fragmentx::Allocator* g_allocator = nullptr;

// t_in_runtime is TLS: only read/write it when g_runtime_state == Ready.
// On macOS, TLS may not work during early library load; guard with the state.
static thread_local bool t_in_runtime = false;
static std::atomic<bool> g_status_reported{false};
static bool g_policy_requested = false;
static pid_t g_runtime_owner_pid = 0;

static void write_runtime_status(char status) noexcept {
  if (status == 'R' || status == 'F') {
    const char* value = std::getenv("FRAGMENTX_RUNTIME_STATUS_FD");
    if (!value || !*value) return;
    int fd = 0;
    for (const char* p = value; *p; ++p) {
      if (*p < '0' || *p > '9' || fd > (INT_MAX - (*p - '0')) / 10) return;
      fd = fd * 10 + (*p - '0');
    }
    if (fd < 3) return;

    // The pipe is only for the launcher's initial ready/error handshake.
    // Prevent exec'd descendants from inheriting it after a successful load;
    // policy completion uses a separate process-id tagged status file.
    if (status == 'R') {
      const int descriptor_flags = ::fcntl(fd, F_GETFD);
      if (descriptor_flags >= 0)
        (void)::fcntl(fd, F_SETFD, descriptor_flags | FD_CLOEXEC);
      (void)::unsetenv("FRAGMENTX_RUNTIME_STATUS_FD");
    }

    // Use write directly during allocator initialization.
    ssize_t result;
    do { result = ::write(fd, &status, sizeof(status)); }
    while (result < 0 && errno == EINTR);
    return;
  }

  const char* path = std::getenv("FRAGMENTX_POLICY_STATUS_FILE");
  if (!path || !*path) return;
  int fd = ::open(path, O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) return;

  char record[64]{};
  const int length = std::snprintf(record, sizeof(record), "%ld %c\n",
                                   static_cast<long>(::getpid()), status);
  if (length > 0 && static_cast<std::size_t>(length) < sizeof(record)) {
    ssize_t result;
    do { result = ::write(fd, record, static_cast<std::size_t>(length)); }
    while (result < 0 && errno == EINTR);
  }
  (void)::close(fd);
}

static void report_runtime_status(char status) noexcept {
  if (g_status_reported.exchange(true, std::memory_order_acq_rel)) return;
  write_runtime_status(status);
}

static void print_runtime_summary() noexcept {
  if (!g_allocator) return;
  auto stats = g_allocator->statistics();
  std::fprintf(stderr, "\n=======================================================\n");
  std::fprintf(stderr, " FragmentX Native Allocator Runtime Summary\n");
  std::fprintf(stderr, "=======================================================\n");
  std::fprintf(stderr, " Active Policy:         %s\n",
               g_allocator->has_policy()
                   ? g_allocator->active_policy_name().c_str()
                   : "Default (Safe General-Purpose)");
  std::fprintf(stderr, " Total Allocations:     %llu\n",
               static_cast<unsigned long long>(stats.total_allocations));
  std::fprintf(stderr, " Total Deallocations:   %llu\n",
               static_cast<unsigned long long>(stats.total_deallocations));
  std::fprintf(stderr, " Live Allocations:      %llu\n",
               static_cast<unsigned long long>(
                   stats.total_allocations >= stats.total_deallocations
                       ? stats.total_allocations - stats.total_deallocations : 0));
  std::fprintf(stderr, " Live Requested Bytes:  %llu bytes\n",
               static_cast<unsigned long long>(stats.live_bytes));
  std::fprintf(stderr, " Live Reserved Bytes:   %llu bytes\n",
               static_cast<unsigned long long>(stats.reserved_bytes));
  std::fprintf(stderr, " Active Arenas:         %u\n",   stats.active_arenas);
  std::fprintf(stderr, " Active Thread Caches:  %u\n",   stats.active_thread_caches);
  std::fprintf(stderr, " Thread Cache Blocks:   %llu\n",
               static_cast<unsigned long long>(stats.thread_cache_blocks));
  std::fprintf(stderr, " Cache Hits:            %llu\n",
               static_cast<unsigned long long>(stats.cache_hits));
  std::fprintf(stderr, " Cache Misses:          %llu\n",
               static_cast<unsigned long long>(stats.cache_misses));
  std::fprintf(stderr, " Fallback Allocations:  %llu\n",
               static_cast<unsigned long long>(stats.fallback_allocations));
  std::fprintf(stderr, " Policy-routed Allocations: %llu\n",
               static_cast<unsigned long long>(stats.policy_routed_allocations));
  std::fprintf(stderr, " Internal Slack:        %.2f%%\n",
               stats.internal_fragmentation_ratio * 100.0);
  std::fprintf(stderr, " Active Region Capacity (not RSS): %llu bytes\n",
               static_cast<unsigned long long>(stats.active_region_reserved_bytes));
  std::fprintf(stderr, " Region Bump Cursor (high-water):  %llu bytes\n",
               static_cast<unsigned long long>(stats.region_bump_used_bytes));
  std::fprintf(stderr, " Metadata Memory:       %llu bytes\n",
               static_cast<unsigned long long>(stats.metadata_bytes));
  std::fprintf(stderr, "=======================================================\n\n");
}

static void ensure_runtime_initialized() noexcept {
  int cur = g_runtime_state.load(std::memory_order_acquire);
  if (cur == static_cast<int>(RuntimeState::Ready) ||
      cur == static_cast<int>(RuntimeState::Failed)) {
    return;
  }

  int expected = static_cast<int>(RuntimeState::Uninitialized);
  if (!g_runtime_state.compare_exchange_strong(
          expected, static_cast<int>(RuntimeState::Initializing),
          std::memory_order_acq_rel)) {
    // Another thread is initializing.  Spin briefly then return; callers
    // will fall back to the system allocator until Ready.
    for (int i = 0; i < 10000; ++i) {
      cur = g_runtime_state.load(std::memory_order_acquire);
      if (cur != static_cast<int>(RuntimeState::Initializing)) break;
#if defined(__aarch64__)
      asm volatile("yield");
#elif defined(__x86_64__) || defined(__i386__)
      __builtin_ia32_pause();
#endif
    }
    return;
  }

  // We won the race.  Resolve libc symbols first (Linux only; macOS uses zones).
  resolve_libc_symbols();

  fragmentx::Config config;
  config.fallback_to_system = true;

  const char* policy_env  = std::getenv("FRAGMENTX_POLICY");
  const bool  policy_requested = (policy_env && policy_env[0] != '\0');
  g_policy_requested = policy_requested;
  if (policy_requested) config.policy_path = policy_env;

  try {
    g_allocator = ::new (static_cast<void*>(g_allocator_storage))
        fragmentx::Allocator(config);

    if (policy_requested && !g_allocator->has_policy()) {
      std::fprintf(stderr,
                   "FragmentX Error: Requested policy '%s' failed to load or validate.\n"
                   "Refusing silent fallback. Terminating.\n",
                   policy_env);
      g_runtime_state.store(static_cast<int>(RuntimeState::Failed),
                            std::memory_order_release);
      report_runtime_status('F');
      std::abort();
    }
    g_runtime_state.store(static_cast<int>(RuntimeState::Ready),
                          std::memory_order_release);
    g_runtime_owner_pid = ::getpid();
    report_runtime_status('R');
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FragmentX Initialization Exception: %s\n", e.what());
    g_runtime_state.store(static_cast<int>(RuntimeState::Failed),
                          std::memory_order_release);
    report_runtime_status('F');
    if (policy_requested) std::abort();
  } catch (...) {
    std::fprintf(stderr, "FragmentX Initialization: Unknown fatal error\n");
    g_runtime_state.store(static_cast<int>(RuntimeState::Failed),
                          std::memory_order_release);
    report_runtime_status('F');
    if (policy_requested) std::abort();
  }
}

__attribute__((constructor))
static void runtime_constructor() noexcept {
  // Eagerly initialize so that by the time user code runs the allocator is
  // ready and t_in_runtime (TLS) is safe to use.
  ensure_runtime_initialized();
}

__attribute__((destructor))
static void runtime_destructor() noexcept {
  if (g_runtime_owner_pid != 0 && ::getpid() == g_runtime_owner_pid &&
      g_policy_requested && g_allocator) {
    const auto stats = g_allocator->statistics();
    write_runtime_status(stats.policy_routed_allocations ? 'P' : 'N');
  }
  const char* s = std::getenv("FRAGMENTX_SUMMARY");
  if (s && s[0] != '\0' && s[0] != '0') {
    print_runtime_summary();
  }
}

// ─── Helper: is the runtime ready and not in a recursive call? ────────────────
static inline bool runtime_ready() noexcept {
  return g_runtime_state.load(std::memory_order_acquire) ==
         static_cast<int>(RuntimeState::Ready);
}

} // anonymous namespace

// ─── Public Malloc-Compatible Allocation Implementations ─────────────────────

extern "C" {

void fragmentx_free(void* ptr) noexcept;

static uint64_t fragmentx_callsite_hash(const void* address) noexcept {
  if (!runtime_ready() || t_in_runtime) return 0;
  t_in_runtime = true;
  const uint64_t hash = fragmentx::site_hash_from_address(address);
  t_in_runtime = false;
  return hash;
}

#if defined(__GNUC__) || defined(__clang__)
#  define FRAGMENTX_CURRENT_CALLSITE_HASH() \
    fragmentx_callsite_hash(__builtin_return_address(0))
#else
#  define FRAGMENTX_CURRENT_CALLSITE_HASH() uint64_t{0}
#endif

static void* fragmentx_allocate_at_site(std::size_t size, std::size_t alignment,
                                        uint64_t site_hash) noexcept {
  if (!runtime_ready() || t_in_runtime) {
    // Bootstrap and allocator-internal allocations stay with the underlying
    // allocator. FragmentX allocations are only returned after initialization.
    void* p = sys_malloc(size);
    if (!p) p = bootstrap_alloc(size);
    return p;
  }
  t_in_runtime = true;
  void* ptr = g_allocator->allocate_at_site(size, site_hash, alignment);
  t_in_runtime = false;
  if (!ptr) errno = ENOMEM;
  return ptr;
}

static void* fragmentx_calloc_at_site(std::size_t nmemb, std::size_t size,
                                      uint64_t site_hash) noexcept {
  if (nmemb != 0 && size > SIZE_MAX / nmemb) { errno = ENOMEM; return nullptr; }
  const std::size_t total = nmemb * size;
  void* ptr = fragmentx_allocate_at_site(total, 0, site_hash);
  if (ptr) std::memset(ptr, 0, total);
  return ptr;
}

static void* fragmentx_realloc_at_site(void* ptr, std::size_t new_size,
                                       uint64_t site_hash) noexcept {
  if (!ptr) return fragmentx_allocate_at_site(new_size, 0, site_hash);
  if (!new_size) { fragmentx_free(ptr); return nullptr; }
  if (is_bootstrap(ptr)) {
    void* new_ptr = fragmentx_allocate_at_site(new_size, 0, site_hash);
    if (!new_ptr) return nullptr;
    std::memcpy(new_ptr, ptr, std::min(bootstrap_usable_size(ptr), new_size));
    return new_ptr;
  }
  if (!runtime_ready() || t_in_runtime) return sys_realloc(ptr, new_size);

  t_in_runtime = true;
  const bool owned = g_allocator->owns(ptr);
  void* new_ptr = owned
      ? g_allocator->reallocate_at_site(ptr, new_size, site_hash, 0)
      : nullptr;
  t_in_runtime = false;
  if (!owned) return sys_realloc(ptr, new_size);
  if (!new_ptr) errno = ENOMEM;
  return new_ptr;
}

static void* fragmentx_memalign_at_site(std::size_t alignment, std::size_t size,
                                        uint64_t site_hash) noexcept {
  if (!alignment || (alignment & (alignment - 1))) { errno = EINVAL; return nullptr; }

  if (!runtime_ready() || t_in_runtime) {
#if defined(__linux__)
    auto memalign_fn = real_memalign.load(std::memory_order_acquire);
    if (!memalign_fn) {
      resolve_libc_symbols();
      memalign_fn = real_memalign.load(std::memory_order_acquire);
    }
    if (memalign_fn) return memalign_fn(alignment, size);
    auto posix_memalign_fn = real_posix_memalign.load(std::memory_order_acquire);
    if (posix_memalign_fn) {
      void* ptr = nullptr;
      if (posix_memalign_fn(&ptr, alignment, size) == 0) return ptr;
    }
#endif
    return bootstrap_alloc(size, alignment);
  }

  t_in_runtime = true;
  void* ptr = g_allocator->allocate_at_site(size, site_hash, alignment);
  t_in_runtime = false;
  if (!ptr) errno = ENOMEM;
  return ptr;
}

void* fragmentx_malloc(std::size_t size) noexcept {
  const uint64_t site = FRAGMENTX_CURRENT_CALLSITE_HASH();
  return fragmentx_allocate_at_site(size, 0, site);
}

void fragmentx_free(void* ptr) noexcept {
  if (!ptr) return;
  if (is_bootstrap(ptr)) return; // bootstrap allocations are never freed

  if (!runtime_ready() || t_in_runtime) {
    // Pre-init or recursive: delegate to system free directly.
    sys_free(ptr);
    return;
  }

  t_in_runtime = true;
  const bool reclaimed = g_allocator->deallocate_if_owned(ptr);
  t_in_runtime = false;
  if (!reclaimed) {
    // Pointer was not allocated by FragmentX (e.g. pre-init system allocation).
    sys_free(ptr);
  }
}

void* fragmentx_calloc(std::size_t nmemb, std::size_t size) noexcept {
  const uint64_t site = FRAGMENTX_CURRENT_CALLSITE_HASH();
  return fragmentx_calloc_at_site(nmemb, size, site);
}

void* fragmentx_realloc(void* ptr, std::size_t new_size) noexcept {
  return fragmentx_realloc_at_site(ptr, new_size,
                                   FRAGMENTX_CURRENT_CALLSITE_HASH());
}

void* fragmentx_reallocarray(void* ptr, std::size_t nmemb, std::size_t size) noexcept {
  if (nmemb && size > SIZE_MAX / nmemb) { errno = ENOMEM; return nullptr; }
  return fragmentx_realloc_at_site(ptr, nmemb * size,
                                   FRAGMENTX_CURRENT_CALLSITE_HASH());
}

void* fragmentx_memalign(std::size_t alignment, std::size_t size) noexcept {
  return fragmentx_memalign_at_site(alignment, size,
                                    FRAGMENTX_CURRENT_CALLSITE_HASH());
}

void* fragmentx_aligned_alloc(std::size_t alignment, std::size_t size) noexcept {
  if (!alignment || (alignment & (alignment - 1)) || (size % alignment)) {
    errno = EINVAL;
    return nullptr;
  }
  return fragmentx_memalign_at_site(alignment, size,
                                    FRAGMENTX_CURRENT_CALLSITE_HASH());
}

int fragmentx_posix_memalign(void** memptr, std::size_t alignment,
                              std::size_t size) noexcept {
  if (!memptr) return EINVAL;
  if (alignment < sizeof(void*) || (alignment & (alignment - 1))) return EINVAL;
  void* ptr = fragmentx_memalign_at_site(alignment, size,
                                         FRAGMENTX_CURRENT_CALLSITE_HASH());
  if (!ptr && size) return ENOMEM;
  *memptr = ptr;
  return 0;
}

void* fragmentx_valloc(std::size_t size) noexcept {
  long ps = ::sysconf(_SC_PAGESIZE);
  if (ps <= 0) ps = 4096;
  return fragmentx_memalign_at_site(static_cast<std::size_t>(ps), size,
                                    FRAGMENTX_CURRENT_CALLSITE_HASH());
}

void* fragmentx_pvalloc(std::size_t size) noexcept {
  long ps = ::sysconf(_SC_PAGESIZE);
  if (ps <= 0) ps = 4096;
  const auto page = static_cast<std::size_t>(ps);
  if (size > SIZE_MAX - (page - 1)) { errno = ENOMEM; return nullptr; }
  return fragmentx_memalign_at_site(page, (size + page - 1) & ~(page - 1),
                                     FRAGMENTX_CURRENT_CALLSITE_HASH());
}

std::size_t fragmentx_malloc_usable_size(void* ptr) noexcept {
  if (!ptr) return 0;
  if (is_bootstrap(ptr)) return bootstrap_usable_size(ptr);
  if (runtime_ready() && g_allocator) {
    std::size_t sz = g_allocator->usable_size(ptr);
    if (sz) return sz;
  }
  return sys_usable_size(ptr);
}

#if defined(__APPLE__)
std::size_t fragmentx_malloc_size(const void* ptr) noexcept {
  if (!ptr) return 0;
  if (is_bootstrap(ptr)) return bootstrap_usable_size(ptr);
  if (runtime_ready() && g_allocator) {
    std::size_t sz = g_allocator->usable_size(ptr);
    if (sz) return sz;
  }
  return sys_usable_size(ptr);
}
#endif

// ─── Standard C / POSIX Symbol Definitions (Linux ELF LD_PRELOAD) ────────────

#if defined(__linux__)

void* malloc(std::size_t size)                            noexcept { return fragmentx_allocate_at_site(size, 0, FRAGMENTX_CURRENT_CALLSITE_HASH()); }
void  free(void* ptr)                                     noexcept { fragmentx_free(ptr); }
void* calloc(std::size_t n, std::size_t sz)               noexcept { return fragmentx_calloc_at_site(n, sz, FRAGMENTX_CURRENT_CALLSITE_HASH()); }
void* realloc(void* ptr, std::size_t sz)                  noexcept { return fragmentx_realloc_at_site(ptr, sz, FRAGMENTX_CURRENT_CALLSITE_HASH()); }
void* reallocarray(void* ptr, std::size_t n, std::size_t sz) noexcept { if (n && sz > SIZE_MAX / n) { errno = ENOMEM; return nullptr; } return fragmentx_realloc_at_site(ptr, n * sz, FRAGMENTX_CURRENT_CALLSITE_HASH()); }
void* memalign(std::size_t al, std::size_t sz)            noexcept { return fragmentx_memalign_at_site(al, sz, FRAGMENTX_CURRENT_CALLSITE_HASH()); }
void* aligned_alloc(std::size_t al, std::size_t sz)       noexcept { if (!al || (al & (al - 1)) || (sz % al)) { errno = EINVAL; return nullptr; } return fragmentx_memalign_at_site(al, sz, FRAGMENTX_CURRENT_CALLSITE_HASH()); }
int   posix_memalign(void** mp, std::size_t al, std::size_t sz) noexcept { if (!mp || al < sizeof(void*) || (al & (al - 1))) return EINVAL; void* p = fragmentx_memalign_at_site(al, sz, FRAGMENTX_CURRENT_CALLSITE_HASH()); if (!p && sz) return ENOMEM; *mp = p; return 0; }
void* valloc(std::size_t sz)                              noexcept { long p = ::sysconf(_SC_PAGESIZE); if (p <= 0) p = 4096; return fragmentx_memalign_at_site(static_cast<std::size_t>(p), sz, FRAGMENTX_CURRENT_CALLSITE_HASH()); }
void* pvalloc(std::size_t sz)                             noexcept { long p = ::sysconf(_SC_PAGESIZE); if (p <= 0) p = 4096; const auto page = static_cast<std::size_t>(p); if (sz > SIZE_MAX - (page - 1)) { errno = ENOMEM; return nullptr; } return fragmentx_memalign_at_site(page, (sz + page - 1) & ~(page - 1), FRAGMENTX_CURRENT_CALLSITE_HASH()); }
std::size_t malloc_usable_size(void* ptr)                 noexcept { return fragmentx_malloc_usable_size(ptr); }

// Glibc internal aliases
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-attributes"
void* __libc_malloc(std::size_t sz)                     noexcept __attribute__((alias("malloc")));
void  __libc_free(void* ptr)                            noexcept __attribute__((alias("free")));
void* __libc_calloc(std::size_t n, std::size_t sz)      noexcept __attribute__((alias("calloc")));
void* __libc_realloc(void* ptr, std::size_t sz)         noexcept __attribute__((alias("realloc")));
void* __libc_memalign(std::size_t al, std::size_t sz)   noexcept __attribute__((alias("memalign")));
void* __libc_valloc(std::size_t sz)                     noexcept __attribute__((alias("valloc")));
void* __libc_pvalloc(std::size_t sz)                    noexcept __attribute__((alias("pvalloc")));
#pragma GCC diagnostic pop

#endif // __linux__

// ─── macOS DYLD Dynamic Interposition ────────────────────────────────────────
// The __DATA,__interpose section tells dyld to replace every call to the
// replacee with the replacement function.  We do NOT also define malloc/free
// etc. as top-level symbols here because that would conflict with the system
// declarations on modern Apple SDKs.

#if defined(__APPLE__)

#define FRAGMENTX_DYLD_INTERPOSE(replacement, replacee)                        \
  __attribute__((used)) static struct {                                        \
    const void* replacement; const void* replacee;                             \
  } interpose_##replacee                                                        \
      __attribute__((section("__DATA,__interpose"))) = {                       \
      reinterpret_cast<const void*>(                                           \
          reinterpret_cast<uintptr_t>(&replacement)),                          \
      reinterpret_cast<const void*>(                                           \
          reinterpret_cast<uintptr_t>(&replacee))                              \
  }

FRAGMENTX_DYLD_INTERPOSE(fragmentx_malloc,            malloc);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_free,              free);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_calloc,            calloc);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_realloc,           realloc);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_posix_memalign,    posix_memalign);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_aligned_alloc,     aligned_alloc);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_valloc,            valloc);
FRAGMENTX_DYLD_INTERPOSE(fragmentx_malloc_size,       malloc_size);

#endif // __APPLE__

} // extern "C"
