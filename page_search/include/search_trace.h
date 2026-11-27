#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <sys/syscall.h>
#include <unistd.h>
#include <time.h>

namespace diskann {
inline uint64_t monotonic_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline uint64_t thread_cpu_ns() {
  timespec ts{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return uint64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}
struct SearchEvent {
  uint64_t beam_id, timestamp_ns;
  long thread_id;
  std::string event;
  int64_t page_id, node_id;
};
struct QueryTrace {
  std::mutex mutex;
  std::vector<SearchEvent> events;
  void emit(uint64_t beam, const char *event, int64_t page = -1, int64_t node = -1) {
    SearchEvent item{beam, monotonic_ns(), syscall(SYS_gettid), event, page, node};
    std::lock_guard<std::mutex> lock(mutex);
    events.push_back(std::move(item));
  }
};
} // namespace diskann
