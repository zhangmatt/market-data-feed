#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

#include <time.h>

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

namespace mdf {

[[nodiscard]] inline std::uint64_t now_ns() noexcept {
  timespec ts {};
#if defined(CLOCK_MONOTONIC_RAW)
  clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
#else
  clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
  return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ULL +
         static_cast<std::uint64_t>(ts.tv_nsec);
}

[[nodiscard]] inline bool pin_current_thread_to_cpu(int cpu) noexcept {
#if defined(__linux__)
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
#else
  (void)cpu;
  return false;
#endif
}

struct Distribution {
  std::uint64_t median = 0;
  std::uint64_t p99 = 0;
  std::uint64_t p999 = 0;
  std::uint64_t min = 0;
  std::uint64_t max = 0;
};

[[nodiscard]] inline std::uint64_t percentile_sorted(
    const std::vector<std::uint64_t>& sorted, double p) noexcept {
  if (sorted.empty()) {
    return 0;
  }
  const double pos = p * static_cast<double>(sorted.size() - 1);
  return sorted[static_cast<std::size_t>(pos + 0.5)];
}

[[nodiscard]] inline Distribution summarize_distribution(
    std::vector<std::uint64_t> values) {
  if (values.empty()) {
    return {};
  }
  std::sort(values.begin(), values.end());
  return {percentile_sorted(values, 0.50),
          percentile_sorted(values, 0.99),
          percentile_sorted(values, 0.999),
          values.front(),
          values.back()};
}

struct HistogramBucket {
  std::uint64_t upper_ns = 0;
  std::uint64_t count = 0;
};

[[nodiscard]] inline std::vector<HistogramBucket> latency_histogram(
    const std::vector<std::uint64_t>& values) {
  constexpr std::uint64_t bounds[] = {50,   100,  150,  200,  300,  500,
                                      750,  1000, 1500, 2000, 3000, 5000,
                                      10000, 20000, 50000, 100000};
  std::vector<HistogramBucket> buckets;
  buckets.reserve(std::size(bounds));
  for (std::uint64_t bound : bounds) {
    buckets.push_back({bound, 0});
  }
  for (std::uint64_t value : values) {
    auto it = std::lower_bound(
        buckets.begin(), buckets.end(), value,
        [](const HistogramBucket& bucket, std::uint64_t needle) {
          return bucket.upper_ns < needle;
        });
    if (it != buckets.end()) {
      ++it->count;
    }
  }
  return buckets;
}

[[nodiscard]] inline std::string histogram_plot(
    const std::vector<HistogramBucket>& buckets) {
  std::uint64_t max_count = 0;
  for (const HistogramBucket& bucket : buckets) {
    max_count = std::max(max_count, bucket.count);
  }
  std::string out;
  for (const HistogramBucket& bucket : buckets) {
    const std::size_t bars =
        max_count == 0 ? 0 : static_cast<std::size_t>((bucket.count * 40) / max_count);
    out += "<= ";
    out += std::to_string(bucket.upper_ns);
    out += " ns | ";
    out.append(bars, '#');
    out += " ";
    out += std::to_string(bucket.count);
    out += "\n";
  }
  return out;
}

}  // namespace mdf
