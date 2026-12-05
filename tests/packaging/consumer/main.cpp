#include <fragmentx/allocator.hpp>

#include <cstdint>
#include <cstring>

int main() {
  fragmentx::Allocator allocator;
  void* value = allocator.allocate(257, 128);
  if (!value || reinterpret_cast<std::uintptr_t>(value) % 128 != 0) return 1;
  std::memset(value, 0x5a, 257);
  if (!allocator.owns(value) || allocator.usable_size(value) < 257) return 2;
  allocator.deallocate(value);
  return allocator.owns(value) ? 3 : 0;
}
