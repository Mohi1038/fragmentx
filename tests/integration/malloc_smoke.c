#if defined(__linux__)
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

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

int main(void) {
  unsigned char* data = (unsigned char*)malloc(37);
  if (!data) return 1;
  memset(data, 0x5a, 37);

  unsigned char* grown = (unsigned char*)realloc(data, 4097);
  if (!grown || grown[0] != 0x5a || grown[36] != 0x5a) return 2;

  errno = 0;
  void* failed = realloc(grown, SIZE_MAX);
  if (failed != NULL || (errno != ENOMEM && errno != 0)) return 3;
  if (grown[0] != 0x5a) return 4;

  unsigned char* zeroed = (unsigned char*)calloc(64, 8);
  if (!zeroed) return 5;
  for (size_t i = 0; i < 512; ++i)
    if (zeroed[i] != 0) return 6;

  void* aligned = NULL;
  if (posix_memalign(&aligned, 4096, 777) != 0 || !aligned ||
      ((uintptr_t)aligned % 4096) != 0) return 7;

  void* c_aligned = aligned_alloc(256, 1024);
  if (!c_aligned || ((uintptr_t)c_aligned % 256) != 0) return 8;

  void* invalid_output = (void*)(uintptr_t)0x1234;
  if (posix_memalign(&invalid_output, 3, 100) != EINVAL ||
      invalid_output != (void*)(uintptr_t)0x1234) return 9;

  errno = 0;
  // Volatile operands prevent an optimizing compiler from folding the call
  // into a constant null result without invoking the interposed calloc.
  volatile size_t overflow_count = SIZE_MAX;
  volatile size_t overflow_size = 2;
  void* (*volatile calloc_fn)(size_t, size_t) = calloc;
  if (calloc_fn(overflow_count, overflow_size) != NULL || errno != ENOMEM) return 10;

#if defined(__linux__)
  unsigned char* reallocarray_data = (unsigned char*)malloc(32);
  if (!reallocarray_data) return 11;
  memset(reallocarray_data, 0x6d, 32);
  errno = 0;
  void* (*volatile reallocarray_fn)(void*, size_t, size_t) = reallocarray;
  if (reallocarray_fn(reallocarray_data, overflow_count, overflow_size) != NULL ||
      errno != ENOMEM || reallocarray_data[0] != 0x6d ||
      reallocarray_data[31] != 0x6d) return 12;
  free(reallocarray_data);
#endif

  ThreadArgs args = {grown, NULL};
  pthread_t thread;
  if (pthread_create(&thread, NULL, thread_worker, &args) != 0) return 13;
  grown = NULL;
  if (pthread_join(thread, NULL) != 0 || !args.allocated_on_thread) return 14;
  free(args.allocated_on_thread);  // cross-thread free

  void* large = malloc(4 * 1024 * 1024);
  if (!large) return 15;
  memset(large, 0xa5, 4 * 1024 * 1024);

  free(large);
  free(c_aligned);
  free(aligned);
  free(zeroed);
  return 0;
}
