#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>
#include <thread>
#if defined(_WIN32)
#  include <malloc.h>
#endif

int main() {
  std::unordered_map<std::uint64_t, std::string> response_cache;
  std::vector<std::string> retained_responses;
  std::uint64_t checksum = 0;

  for (std::uint64_t request = 0; request < 256; ++request) {
    std::vector<std::string> tokens;
    tokens.reserve(24);
    for (std::uint64_t token = 0; token < 24; ++token) {
      const std::size_t length = 12 + static_cast<std::size_t>(
          (request * 17 + token * 31) % 180);
      tokens.emplace_back(length, static_cast<char>('a' + (token % 26)));
      checksum += static_cast<unsigned char>(tokens.back()[length / 2]);
    }

    std::string response;
    response.reserve(512);
    for (const auto& token : tokens) {
      response.append(token.data(), token.size());
      response.push_back('|');
    }
    response_cache[request % 96] = response;
    if ((request % 16) == 0) retained_responses.push_back(response);
    if (response_cache.size() > 80)
      response_cache.erase(response_cache.begin());
  }

  // Explicit libc operations make the captured integration workload cover the
  // v1.2 realloc and alignment records in addition to C++ object churn.
  auto allocation_worker = [](std::uint64_t seed) {
    for (std::uint64_t i = 0; i < 96; ++i) {
      const std::size_t size = 24 + static_cast<std::size_t>((seed + i * 13) % 240);
      auto* ptr = static_cast<unsigned char*>(std::malloc(size));
      if (ptr) {
        std::memset(ptr, static_cast<int>(i & 0xffU), size);
        void* grown = std::realloc(ptr, size + 73);
        if (grown) ptr = static_cast<unsigned char*>(grown);
        std::free(ptr);
      }
      void* aligned = nullptr;
#if defined(_WIN32)
      aligned = ::_aligned_malloc(size + 1, 64);
      if (aligned) ::_aligned_free(aligned);
#else
      if (::posix_memalign(&aligned, 64, size + 1) == 0) std::free(aligned);
#endif
    }
  };
  std::vector<std::thread> workers;
  for (uint64_t thread = 0; thread < 4; ++thread)
    workers.emplace_back(allocation_worker, thread * 101);
  for (auto& worker : workers) worker.join();

  std::cout << "requests=256 cache_entries=" << response_cache.size()
            << " retained=" << retained_responses.size()
            << " checksum=" << checksum << '\n';
  return response_cache.empty() ? 1 : 0;
}
