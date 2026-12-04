#include <cstddef>
#include <cstdint>
#include <new>
#include <string>
#include <thread>
#include <vector>

struct alignas(4096) PageAlignedObject {
  unsigned char payload[3000]{};
};

int main() {
  auto* aligned = new PageAlignedObject;
  if (!aligned || reinterpret_cast<std::uintptr_t>(aligned) % alignof(PageAlignedObject))
    return 1;
  aligned->payload[0] = 0x7b;

  std::vector<std::string> values;
  values.reserve(256);
  for (int i = 0; i < 256; ++i)
    values.emplace_back("FragmentX C++ allocator integration " + std::to_string(i));

  std::thread releaser([aligned] {
    if (aligned->payload[0] != 0x7b) std::terminate();
    delete aligned;
  });
  releaser.join();

  return values.size() == 256 ? 0 : 2;
}
