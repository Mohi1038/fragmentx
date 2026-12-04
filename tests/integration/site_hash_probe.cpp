#include <fragmentx/capture.hpp>
#include <iostream>

__attribute__((noinline)) static uint64_t site_from_caller() {
  return fragmentx::site_hash_from_address(__builtin_return_address(0));
}

int main() {
  std::cout << site_from_caller() << '\n';
  return 0;
}
