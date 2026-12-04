#pragma once
// Simple event list keyed by absolute time (CPU cycles = executed instructions, plus idle fast-forward).
#include <functional>
#include <map>

#include "common/types.h"

namespace taurus {

class Scheduler {
 public:
  using Fn = std::function<void()>;
  u64 now() const { return now_; }
  // Schedule `fn` to run `delay` cycles from now. Returns an id usable with cancel().
  u64 schedule(u64 delay, Fn fn) {
    u64 id = ++next_id_;
    events_.emplace(Key{now_ + delay, id}, std::move(fn));
    return id;
  }
  bool cancel(u64 id) {
    for (auto it = events_.begin(); it != events_.end(); ++it)
      if (it->first.id == id) { events_.erase(it); return true; }
    return false;
  }
  bool empty() const { return events_.empty(); }
  // Time of the next event; ~0 if none.
  u64 next_time() const { return events_.empty() ? ~0ull : events_.begin()->first.time; }
  // Advance time to `t` (>= now) and run all events due at or before it, in order.
  void advance_to(u64 t) {
    if (t > now_) now_ = t;
    while (!events_.empty() && events_.begin()->first.time <= now_) {
      auto it = events_.begin();
      Fn fn = std::move(it->second);
      events_.erase(it);
      fn();
    }
  }
  void advance(u64 cycles) { advance_to(now_ + cycles); }

 private:
  struct Key {
    u64 time, id;
    bool operator<(const Key& o) const { return time != o.time ? time < o.time : id < o.id; }
  };
  u64 now_ = 0, next_id_ = 0;
  std::map<Key, Fn> events_;
};

}  // namespace taurus
