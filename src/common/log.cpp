#include "common/log.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_set>

namespace taurus {
namespace log {
namespace {
const char* const kNames[] = {"cpu", "mmu", "bus", "intc", "onenand", "boot", "hw", "fw", "test"};
const char* const kLevels[] = {"E", "W", "I", "D", "T"};
bool g_enabled[static_cast<int>(Cat::count_)];
bool g_init = false;
bool g_quiet = false;
Sink g_sink;
std::unordered_set<u64> g_seen;

void init_from_env() {
  if (g_init) return;
  g_init = true;
  if (const char* e = std::getenv("TAURUS_LOG")) enable(e);
}
}  // namespace

void enable(const std::string& list) {
  g_init = true;
  size_t i = 0;
  while (i <= list.size()) {
    size_t j = list.find(',', i);
    if (j == std::string::npos) j = list.size();
    std::string tok = list.substr(i, j - i);
    if (tok == "all") {
      for (bool& b : g_enabled) b = true;
    } else if (tok == "none") {
      for (bool& b : g_enabled) b = false;
    } else {
      for (int c = 0; c < static_cast<int>(Cat::count_); ++c)
        if (tok == kNames[c]) g_enabled[c] = true;
    }
    i = j + 1;
  }
}

void enable_category(Cat c, bool on) {
  g_init = true;
  g_enabled[static_cast<int>(c)] = on;
}

bool enabled(Cat c) {
  init_from_env();
  return g_enabled[static_cast<int>(c)];
}

const char* name(Cat c) { return kNames[static_cast<int>(c)]; }

void print(Cat c, Level l, const char* fmt, ...) {
  if (g_quiet) return;
  char buf[512];
  int n = std::snprintf(buf, sizeof buf, "[%s:%s] ", kLevels[static_cast<int>(l)], name(c));
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf + n, sizeof buf - static_cast<size_t>(n) - 1, fmt, ap);
  va_end(ap);
  std::string s(buf);
  if (g_sink) {
    g_sink(s);
  } else {
    s.push_back('\n');
    std::fputs(s.c_str(), stderr);
  }
}

void set_sink(Sink s) { g_sink = std::move(s); }
void set_quiet(bool q) { g_quiet = q; }

bool first_time(u64 key) {
  if (g_seen.size() > 100000) return false;
  return g_seen.insert(key).second;
}

}  // namespace log
}  // namespace taurus
