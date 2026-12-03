#pragma once
#include <functional>
#include <string>
#include "common/types.h"

#if defined(__GNUC__) || defined(__clang__)
#define TAURUS_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define TAURUS_PRINTF(a, b)
#endif

namespace taurus {
namespace log {

enum class Cat : int { cpu, mmu, bus, intc, onenand, boot, hw, fw, test, count_ };
enum class Level : int { Error, Warn, Info, Debug, Trace };

// Enable categories from a comma separated list ("cpu,mmu", "all", "none"). Without a call the
// TAURUS_LOG environment variable is read on first use.
void enable(const std::string& list);
void enable_category(Cat c, bool on = true);
bool enabled(Cat c);
const char* name(Cat c);

// Error and Warn are always printed; Info/Debug/Trace only when the category is enabled.
void print(Cat c, Level l, const char* fmt, ...) TAURUS_PRINTF(3, 4);

// Redirect output (nullptr restores stderr). Used by tests.
using Sink = std::function<void(const std::string&)>;
void set_sink(Sink s);
void set_quiet(bool q);  // drop everything (tests)

// Returns true the first time `key` is seen (bounded memory: after many keys it stops logging new ones).
bool first_time(u64 key);

// Allows `burst` events, then one in every `period`.
struct RateLimit {
  explicit RateLimit(u32 burst = 16, u32 period = 1024) : burst_(burst), period_(period) {}
  bool allow() {
    ++n_;
    return n_ <= burst_ || (n_ % period_) == 0;
  }
  u32 burst_, period_, n_ = 0;
};

}  // namespace log
}  // namespace taurus

#define TLOG(cat, lvl, ...)                                                               \
  do {                                                                                    \
    if ((lvl) <= ::taurus::log::Level::Warn || ::taurus::log::enabled(cat))               \
      ::taurus::log::print((cat), (lvl), __VA_ARGS__);                                    \
  } while (0)
