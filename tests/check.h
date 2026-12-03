// Minimal unit test framework: TEST(name) { CHECK(cond); CHECK_EQ(a, b); }
#pragma once
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace tt {
struct TestCase { const char* name; void (*fn)(); };
inline std::vector<TestCase>& registry() { static std::vector<TestCase> r; return r; }
struct Registrar { Registrar(const char* n, void (*f)()) { registry().push_back({n, f}); } };
inline int& failures() { static int f = 0; return f; }
inline int& checks() { static int c = 0; return c; }
}  // namespace tt

#define TEST(name)                                          \
  static void test_##name();                                \
  static tt::Registrar reg_##name(#name, test_##name);      \
  static void test_##name()

#define CHECK(cond)                                                                       \
  do {                                                                                    \
    ++tt::checks();                                                                       \
    if (!(cond)) { ++tt::failures(); std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
  } while (0)

#define CHECK_EQ(a, b)                                                                    \
  do {                                                                                    \
    ++tt::checks();                                                                       \
    unsigned long long va_ = static_cast<unsigned long long>(a), vb_ = static_cast<unsigned long long>(b); \
    if (va_ != vb_) {                                                                     \
      ++tt::failures();                                                                   \
      std::printf("  FAIL %s:%d: %s == %s (0x%llx vs 0x%llx)\n", __FILE__, __LINE__, #a, #b, va_, vb_); \
    }                                                                                     \
  } while (0)
