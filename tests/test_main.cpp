#include <cstring>

#include "check.h"
#include "common/log.h"

int main(int argc, char** argv) {
  taurus::log::set_quiet(true);
  const char* filter = argc > 1 ? argv[1] : nullptr;
  int ran = 0, bad = 0;
  for (auto& t : tt::registry()) {
    if (filter && !std::strstr(t.name, filter)) continue;
    int before = tt::failures();
    t.fn();
    ++ran;
    if (tt::failures() != before) { ++bad; std::printf("[FAIL] %s\n", t.name); }
  }
  std::printf("%d tests, %d failed, %d checks, %d check failures\n", ran, bad, tt::checks(), tt::failures());
  return tt::failures() ? 1 : 0;
}
