#include "mdf/book.hpp"
#include "mdf/itch.hpp"
#include "mdf/mmap_file.hpp"
#include "mdf/spsc_ring.hpp"
#include "mdf/timing.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <new>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

std::atomic<bool> g_track_allocations {false};
std::atomic<std::uint64_t> g_allocations {0};

}  // namespace

void* operator new(std::size_t size) {
  if (g_track_allocations.load(std::memory_order_relaxed)) {
    g_allocations.fetch_add(1, std::memory_order_relaxed);
  }
  if (void* p = std::malloc(size)) {
    return p;
  }
  throw std::bad_alloc();
}

void* operator new[](std::size_t size) {
  if (g_track_allocations.load(std::memory_order_relaxed)) {
    g_allocations.fetch_add(1, std::memory_order_relaxed);
  }
  if (void* p = std::malloc(size)) {
    return p;
  }
  throw std::bad_alloc();
}

void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {

struct Args {
  std::string file;
  int repeats = 3;
  int warmup = 1;
  std::size_t ring_capacity = 1U << 16U;
  std::string metrics_md;
};

struct RunResult {
  std::string name;
  std::uint64_t messages = 0;
  double seconds = 0.0;
  double messages_per_sec = 0.0;
  std::uint64_t hot_path_allocations = 0;
  mdf::Distribution latency;
  std::vector<mdf::HistogramBucket> histogram;
};

std::uint64_t parse_u64(std::string_view s) {
  return std::strtoull(std::string(s).c_str(), nullptr, 10);
}

int parse_i32(std::string_view s) {
  return static_cast<int>(std::strtol(std::string(s).c_str(), nullptr, 10));
}

void usage(const char* argv0) {
  std::cerr << "usage: " << argv0
            << " --file PATH [--repeats N] [--warmup N]"
               " [--ring-capacity N] [--metrics-md PATH]\n";
}

Args parse_args(int argc, char** argv) {
  Args args;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    auto need_value = [&](std::string_view name) -> std::string_view {
      if (i + 1 >= argc) {
        throw std::runtime_error(std::string("missing value for ") + std::string(name));
      }
      return argv[++i];
    };

    if (arg == "--file") {
      args.file = std::string(need_value(arg));
    } else if (arg == "--repeats") {
      args.repeats = parse_i32(need_value(arg));
    } else if (arg == "--warmup") {
      args.warmup = parse_i32(need_value(arg));
    } else if (arg == "--ring-capacity") {
      args.ring_capacity = static_cast<std::size_t>(parse_u64(need_value(arg)));
    } else if (arg == "--metrics-md") {
      args.metrics_md = std::string(need_value(arg));
    } else if (arg == "--help" || arg == "-h") {
      usage(argv[0]);
      std::exit(0);
    } else {
      throw std::runtime_error(std::string("unknown argument: ") + std::string(arg));
    }
  }
  if (args.file.empty()) {
    throw std::runtime_error("missing --file");
  }
  if (args.repeats <= 0 || args.warmup < 0) {
    throw std::runtime_error("repeats must be positive and warmup non-negative");
  }
  return args;
}

const char* parse_error_name(mdf::itch::ParseError error) {
  switch (error) {
    case mdf::itch::ParseError::None:
      return "none";
    case mdf::itch::ParseError::TruncatedLength:
      return "truncated_length";
    case mdf::itch::ParseError::TruncatedPayload:
      return "truncated_payload";
    case mdf::itch::ParseError::UnknownType:
      return "unknown_type";
    case mdf::itch::ParseError::BadLength:
      return "bad_length";
  }
  return "unknown";
}

template <typename Msg>
void remember_symbol_from_msg(std::vector<mdf::itch::Symbol>& symbols,
                              const Msg& msg) {
  using T = std::remove_cvref_t<Msg>;
  if constexpr (std::is_same_v<T, mdf::itch::AddOrder> ||
                std::is_same_v<T, mdf::itch::Trade>) {
    const auto symbol = mdf::itch::symbol_key(msg.stock);
    if (std::find(symbols.begin(), symbols.end(), symbol) == symbols.end()) {
      symbols.push_back(symbol);
    }
  }
}

mdf::OptimizedOrderBook make_optimized_book(
    const mdf::BookConfig& cfg, const std::vector<mdf::itch::Symbol>& symbols) {
  mdf::OptimizedOrderBook book(cfg);
  for (const auto symbol : symbols) {
    book.reserve_symbol(symbol);
  }
  return book;
}

template <typename Book, typename MakeBook>
RunResult run_single(std::string name, std::span<const std::byte> bytes,
                     std::uint64_t expected_messages, MakeBook&& make_book,
                     bool track_allocations = false) {
  Book book = make_book();
  std::vector<std::uint64_t> latencies;
  latencies.reserve(expected_messages);

  g_allocations.store(0, std::memory_order_relaxed);
  g_track_allocations.store(track_allocations, std::memory_order_release);
  const std::uint64_t start = mdf::now_ns();
  const auto result = mdf::itch::parse_buffer(bytes, [&](const auto& msg) {
    const std::uint64_t t0 = mdf::now_ns();
    book.apply(msg);
    const std::uint64_t t1 = mdf::now_ns();
    latencies.push_back(t1 - t0);
  });
  const std::uint64_t end = mdf::now_ns();
  g_track_allocations.store(false, std::memory_order_release);

  if (result.error != mdf::itch::ParseError::None) {
    std::ostringstream oss;
    oss << "parse error " << parse_error_name(result.error) << " at offset "
        << result.offset;
    throw std::runtime_error(oss.str());
  }

  const double seconds = static_cast<double>(end - start) / 1e9;
  RunResult out;
  out.name = std::move(name);
  out.messages = result.messages;
  out.seconds = seconds;
  out.messages_per_sec = seconds == 0.0 ? 0.0 : static_cast<double>(result.messages) / seconds;
  out.hot_path_allocations = g_allocations.load(std::memory_order_relaxed);
  out.histogram = mdf::latency_histogram(latencies);
  out.latency = mdf::summarize_distribution(std::move(latencies));
  return out;
}

struct RingItem {
  const std::byte* payload = nullptr;
  char type = 0;
  std::uint64_t ingest_ns = 0;
  bool stop = false;
};

void apply_ring_item(mdf::OptimizedOrderBook& book, const RingItem& item) {
  switch (item.type) {
    case static_cast<char>(mdf::itch::MessageType::AddOrder):
      book.apply(mdf::itch::message_at<mdf::itch::AddOrder>(item.payload));
      break;
    case static_cast<char>(mdf::itch::MessageType::Execute):
      book.apply(mdf::itch::message_at<mdf::itch::Execute>(item.payload));
      break;
    case static_cast<char>(mdf::itch::MessageType::Cancel):
      book.apply(mdf::itch::message_at<mdf::itch::Cancel>(item.payload));
      break;
    case static_cast<char>(mdf::itch::MessageType::Delete):
      book.apply(mdf::itch::message_at<mdf::itch::Delete>(item.payload));
      break;
    case static_cast<char>(mdf::itch::MessageType::Replace):
      book.apply(mdf::itch::message_at<mdf::itch::Replace>(item.payload));
      break;
    case static_cast<char>(mdf::itch::MessageType::Trade):
      book.apply(mdf::itch::message_at<mdf::itch::Trade>(item.payload));
      break;
    default:
      break;
  }
}

RunResult run_spsc(std::span<const std::byte> bytes, std::uint64_t expected_messages,
                   std::size_t ring_capacity, mdf::BookConfig book_cfg) {
  mdf::SpscRing<RingItem> ring(ring_capacity);
  mdf::OptimizedOrderBook book(book_cfg);
  std::vector<std::uint64_t> latencies;
  latencies.reserve(expected_messages);
  std::atomic<int> parse_error {0};
  std::atomic<std::size_t> parse_offset {0};
  std::atomic<std::uint64_t> parsed_messages {0};

  const std::uint64_t start = mdf::now_ns();
  std::thread consumer([&] {
    (void)mdf::pin_current_thread_to_cpu(1);
    RingItem item;
    for (;;) {
      if (!ring.try_pop(item)) {
        std::this_thread::yield();
        continue;
      }
      if (item.stop) {
        break;
      }
      apply_ring_item(book, item);
      latencies.push_back(mdf::now_ns() - item.ingest_ns);
    }
  });

  std::thread producer([&] {
    (void)mdf::pin_current_thread_to_cpu(0);
    const auto result = mdf::itch::parse_buffer(bytes, [&](const auto& msg) {
      const auto* payload = reinterpret_cast<const std::byte*>(&msg);
      ring.push_spin(RingItem {payload, msg.header.type, mdf::now_ns(), false});
    });
    parsed_messages.store(result.messages, std::memory_order_relaxed);
    if (result.error != mdf::itch::ParseError::None) {
      parse_error.store(static_cast<int>(result.error), std::memory_order_relaxed);
      parse_offset.store(result.offset, std::memory_order_relaxed);
    }
    ring.push_spin(RingItem {.stop = true});
  });

  producer.join();
  consumer.join();
  const std::uint64_t end = mdf::now_ns();

  if (parse_error.load(std::memory_order_relaxed) != 0) {
    const auto error =
        static_cast<mdf::itch::ParseError>(parse_error.load(std::memory_order_relaxed));
    std::ostringstream oss;
    oss << "parse error " << parse_error_name(error) << " at offset "
        << parse_offset.load(std::memory_order_relaxed);
    throw std::runtime_error(oss.str());
  }

  const double seconds = static_cast<double>(end - start) / 1e9;
  RunResult out;
  out.name = "optimized_spsc";
  out.messages = parsed_messages.load(std::memory_order_relaxed);
  out.seconds = seconds;
  out.messages_per_sec = seconds == 0.0 ? 0.0 : static_cast<double>(out.messages) / seconds;
  out.hot_path_allocations = 0;
  out.histogram = mdf::latency_histogram(latencies);
  out.latency = mdf::summarize_distribution(std::move(latencies));
  return out;
}

const RunResult& median_by_throughput(const std::vector<RunResult>& runs) {
  std::vector<const RunResult*> sorted;
  sorted.reserve(runs.size());
  for (const RunResult& run : runs) {
    sorted.push_back(&run);
  }
  std::sort(sorted.begin(), sorted.end(), [](const RunResult* a, const RunResult* b) {
    return a->messages_per_sec < b->messages_per_sec;
  });
  return *sorted[sorted.size() / 2];
}

std::string format_double(double value, int precision = 2) {
  std::ostringstream oss;
  oss << std::fixed << std::setprecision(precision) << value;
  return oss.str();
}

void print_run(const RunResult& run) {
  std::cout << std::left << std::setw(18) << run.name << " messages=" << run.messages
            << " mps=" << format_double(run.messages_per_sec)
            << " median_ns=" << run.latency.median << " p99_ns=" << run.latency.p99
            << " p99.9_ns=" << run.latency.p999 << "\n";
}

std::string resume_block(const RunResult& optimized, const RunResult& baseline,
                         const RunResult& spsc) {
  const double speedup =
      baseline.messages_per_sec == 0.0 ? 0.0 : optimized.messages_per_sec / baseline.messages_per_sec;
  std::ostringstream out;
  out << "RESUME_METRICS\n";
  out << "messages_processed: " << optimized.messages << "\n";
  out << "sustained_messages_per_sec: " << format_double(optimized.messages_per_sec) << "\n";
  out << "latency_median_ns: " << optimized.latency.median << "\n";
  out << "latency_p99_ns: " << optimized.latency.p99 << "\n";
  out << "latency_p99_9_ns: " << optimized.latency.p999 << "\n";
  out << "optimized_hot_path_allocations: " << optimized.hot_path_allocations
      << "\n";
  out << "optimized_vs_baseline_speedup: " << format_double(speedup, 3) << "x\n";
  out << "single_thread_messages_per_sec: " << format_double(optimized.messages_per_sec)
      << "\n";
  out << "spsc_messages_per_sec: " << format_double(spsc.messages_per_sec) << "\n";
  out << "spsc_vs_single_thread: "
      << format_double(optimized.messages_per_sec == 0.0 ? 0.0
                                                          : spsc.messages_per_sec /
                                                                optimized.messages_per_sec,
                       3)
      << "x\n";
  out << "END_RESUME_METRICS\n";
  return out.str();
}

void write_metrics_md(const std::string& path, const RunResult& optimized,
                      const RunResult& baseline, const RunResult& spsc,
                      int repeats, int warmup) {
  std::ofstream out(path, std::ios::trunc);
  if (!out) {
    throw std::runtime_error("failed to write metrics.md");
  }
  out << "# Market Data Feed Metrics\n\n";
  out << "Generated by `make metrics` using " << repeats << " measured run(s) after "
      << warmup << " warmup run(s).\n\n";
  out << "```text\n" << resume_block(optimized, baseline, spsc) << "```\n\n";
  out << "## Latency Distribution Plot\n\n";
  out << "Optimized single-thread per-message apply latency.\n\n";
  out << "```text\n" << mdf::histogram_plot(optimized.histogram) << "```\n\n";
  out << "## Comparison\n\n";
  out << "| implementation | messages/sec | median ns | p99 ns | p99.9 ns |\n";
  out << "| --- | ---: | ---: | ---: | ---: |\n";
  out << "| baseline std::map | " << format_double(baseline.messages_per_sec) << " | "
      << baseline.latency.median << " | " << baseline.latency.p99 << " | "
      << baseline.latency.p999 << " |\n";
  out << "| optimized flat hash | " << format_double(optimized.messages_per_sec)
      << " | " << optimized.latency.median << " | " << optimized.latency.p99
      << " | " << optimized.latency.p999 << " |\n";
  out << "| optimized SPSC | " << format_double(spsc.messages_per_sec) << " | "
      << spsc.latency.median << " | " << spsc.latency.p99 << " | "
      << spsc.latency.p999 << " |\n";
  out << "\nOptimized single-thread hot-path allocations: "
      << optimized.hot_path_allocations << "\n";
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const Args args = parse_args(argc, argv);
    const mdf::MMapFile mmap(args.file);
    const auto bytes = mmap.bytes();

    mdf::itch::MessageCounts counts;
    std::vector<mdf::itch::Symbol> symbols;
    const auto count_result = mdf::itch::parse_buffer(bytes, [&](const auto& msg) {
      counts.bump(msg.header.type);
      remember_symbol_from_msg(symbols, msg);
    });
    if (count_result.error != mdf::itch::ParseError::None) {
      std::cerr << "bench: parse error " << parse_error_name(count_result.error)
                << " at offset " << count_result.offset << "\n";
      return 1;
    }

    mdf::BookConfig cfg;
    cfg.expected_orders = static_cast<std::size_t>(count_result.messages + 1024);
    cfg.expected_symbols = 128;
    cfg.expected_levels_per_side = 512;
    cfg.top_levels = 5;

    std::cout << "input_messages=" << count_result.messages << " A=" << counts.add
              << " E=" << counts.execute << " X=" << counts.cancel
              << " D=" << counts.del << " U=" << counts.replace
              << " P=" << counts.trade << "\n";
    std::cout << "warmup=" << args.warmup << " repeats=" << args.repeats
              << " ring_capacity=" << args.ring_capacity << "\n";

    for (int i = 0; i < args.warmup; ++i) {
      (void)run_single<mdf::OptimizedOrderBook>(
          "warmup_optimized", bytes, count_result.messages,
          [&] { return make_optimized_book(cfg, symbols); });
    }

    std::vector<RunResult> baseline_runs;
    std::vector<RunResult> optimized_runs;
    std::vector<RunResult> spsc_runs;
    baseline_runs.reserve(args.repeats);
    optimized_runs.reserve(args.repeats);
    spsc_runs.reserve(args.repeats);

    for (int i = 0; i < args.repeats; ++i) {
      baseline_runs.push_back(run_single<mdf::ReferenceOrderBook>(
          "baseline_std_map", bytes, count_result.messages,
          [] { return mdf::ReferenceOrderBook(); }));
      optimized_runs.push_back(run_single<mdf::OptimizedOrderBook>(
          "optimized_flat", bytes, count_result.messages,
          [&] { return make_optimized_book(cfg, symbols); }, true));
      spsc_runs.push_back(run_spsc(bytes, count_result.messages, args.ring_capacity, cfg));
      print_run(baseline_runs.back());
      print_run(optimized_runs.back());
      print_run(spsc_runs.back());
    }

    const RunResult& baseline = median_by_throughput(baseline_runs);
    const RunResult& optimized = median_by_throughput(optimized_runs);
    const RunResult& spsc = median_by_throughput(spsc_runs);

    const std::string block = resume_block(optimized, baseline, spsc);
    std::cout << block;

    if (!args.metrics_md.empty()) {
      write_metrics_md(args.metrics_md, optimized, baseline, spsc, args.repeats,
                       args.warmup);
      std::cout << "wrote " << args.metrics_md << "\n";
    }
  } catch (const std::exception& ex) {
    std::cerr << "bench: " << ex.what() << "\n";
    usage(argv[0]);
    return 1;
  }
  return 0;
}
