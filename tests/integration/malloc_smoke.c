#if defined(__linux__)
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__linux__)
#include <dlfcn.h>
#include <malloc.h>
#endif

typedef struct ThreadArgs {
  void* free_on_thread;
  void* allocated_on_thread;
} ThreadArgs;

static void* thread_worker(void* opaque) {
  ThreadArgs* args = (ThreadArgs*)opaque;
  args->allocated_on_thread = malloc(513);
  if (args->allocated_on_thread)
    memset(args->allocated_on_thread, 0x3c, 513);
  free(args->free_on_thread);
  return NULL;
}

int main(int argc, char** argv) {
  if (argc == 2 && strcmp(argv[1], "--status-pipe-descendant") == 0)
    return getenv("FRAGMENTX_RUNTIME_STATUS_FD") == NULL ? 0 : 21;

  // `fragmentx run` uses a one-use status pipe. Its descriptor and environment
  // marker must not leak into a new executable started by this target.
  pid_t descendant = fork();
  if (descendant < 0) return 22;
  if (descendant == 0) {
    execl(argv[0], argv[0], "--status-pipe-descendant", (char*)NULL);
    _exit(127);
  }
  int descendant_status = 0;
  if (waitpid(descendant, &descendant_status, 0) != descendant ||
      !WIFEXITED(descendant_status) || WEXITSTATUS(descendant_status) != 0)
    return 23;

#if defined(__linux__)
  // Ask libc directly for a pointer, then exercise FragmentX's ownership-aware
  // forwarding paths with a pointer that its allocator did not create.
  void* libc_handle = dlopen("libc.so.6", RTLD_NOW | RTLD_LOCAL);
  if (!libc_handle) return 1;
  void* (*libc_malloc_fn)(size_t) =
      (void* (*)(size_t))dlsym(libc_handle, "malloc");
  void* fragmentx_malloc_symbol = dlsym(RTLD_DEFAULT, "malloc");
  if (!libc_malloc_fn || !fragmentx_malloc_symbol ||
      fragmentx_malloc_symbol == (void*)libc_malloc_fn) return 2;
  unsigned char* foreign = (unsigned char*)libc_malloc_fn(64);
  if (!foreign) return 3;
  memset(foreign, 0x29, 64);
  if (malloc_usable_size(foreign) < 64) return 4;
  volatile size_t foreign_failure_size = SIZE_MAX;
  errno = 0;
  if (realloc(foreign, foreign_failure_size) != NULL || errno != ENOMEM ||
      foreign[0] != 0x29 || foreign[63] != 0x29) return 5;
  unsigned char* foreign_grown = (unsigned char*)realloc(foreign, 128);
  if (!foreign_grown || foreign_grown[0] != 0x29 || foreign_grown[63] != 0x29)
    return 6;
  free(foreign_grown);
  dlclose(libc_handle);
#endif

  unsigned char* data = (unsigned char*)malloc(37);
  if (!data) return 6;
  memset(data, 0x5a, 37);

  unsigned char* grown = (unsigned char*)realloc(data, 4097);
  if (!grown || grown[0] != 0x5a || grown[36] != 0x5a) return 7;

  errno = 0;
  volatile size_t impossible_realloc_size = SIZE_MAX;
  void* failed = realloc(grown, impossible_realloc_size);
  if (failed != NULL || (errno != ENOMEM && errno != 0)) return 8;
  if (grown[0] != 0x5a) return 9;

  unsigned char* zeroed = (unsigned char*)calloc(64, 8);
  if (!zeroed) return 10;
  for (size_t i = 0; i < 512; ++i)
    if (zeroed[i] != 0) return 11;

  void* aligned = NULL;
  if (posix_memalign(&aligned, 4096, 777) != 0 || !aligned ||
      ((uintptr_t)aligned % 4096) != 0) return 12;

  void* c_aligned = aligned_alloc(256, 1024);
  if (!c_aligned || ((uintptr_t)c_aligned % 256) != 0) return 13;

  void* invalid_output = (void*)(uintptr_t)0x1234;
  if (posix_memalign(&invalid_output, 3, 100) != EINVAL ||
      invalid_output != (void*)(uintptr_t)0x1234) return 14;

  errno = 0;
  // Volatile operands prevent an optimizing compiler from folding the call
  // into a constant null result without invoking the interposed calloc.
  volatile size_t overflow_count = SIZE_MAX;
  volatile size_t overflow_size = 2;
  void* (*volatile calloc_fn)(size_t, size_t) = calloc;
  if (calloc_fn(overflow_count, overflow_size) != NULL || errno != ENOMEM) return 15;

#if defined(__linux__)
  unsigned char* reallocarray_data = (unsigned char*)malloc(32);
  if (!reallocarray_data) return 16;
  memset(reallocarray_data, 0x6d, 32);
  errno = 0;
  void* (*volatile reallocarray_fn)(void*, size_t, size_t) = reallocarray;
  if (reallocarray_fn(reallocarray_data, overflow_count, overflow_size) != NULL ||
      errno != ENOMEM || reallocarray_data[0] != 0x6d ||
      reallocarray_data[31] != 0x6d) return 17;
  free(reallocarray_data);
#endif

  ThreadArgs args = {grown, NULL};
  pthread_t thread;
  if (pthread_create(&thread, NULL, thread_worker, &args) != 0) return 18;
  grown = NULL;
  if (pthread_join(thread, NULL) != 0 || !args.allocated_on_thread) return 19;
  free(args.allocated_on_thread);  // cross-thread free

  void* large = malloc(4 * 1024 * 1024);
  if (!large) return 20;
  memset(large, 0xa5, 4 * 1024 * 1024);

  free(large);
  free(c_aligned);
  free(aligned);
  free(zeroed);

  // Policy completion must not depend on the target preserving inherited
  // descriptors; Python and other runtimes may close them during startup.
  if (getenv("FRAGMENTX_POLICY_STATUS_FILE")) {
    for (int fd = 3; fd < 64; ++fd) (void)close(fd);
  }
  return 0;
}
