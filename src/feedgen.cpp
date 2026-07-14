#include "mdf/generator.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

std::uint64_t parse_u64(std::string_view s) {
  return std::strtoull(std::string(s).c_str(), nullptr, 10);
}

void usage(const char* argv0) {
  std::cerr << "usage: " << argv0
            << " --output PATH [--messages N] [--symbols N] [--seed N]\n";
}

}  // namespace

int main(int argc, char** argv) {
  std::string output;
  mdf::GeneratorConfig cfg;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    auto need_value = [&](std::string_view name) -> std::string_view {
      if (i + 1 >= argc) {
        throw std::runtime_error(std::string("missing value for ") + std::string(name));
      }
      return argv[++i];
    };

    if (arg == "--output") {
      output = std::string(need_value(arg));
    } else if (arg == "--messages") {
      cfg.messages = parse_u64(need_value(arg));
    } else if (arg == "--symbols") {
      cfg.symbols = static_cast<std::uint32_t>(parse_u64(need_value(arg)));
    } else if (arg == "--seed") {
      cfg.seed = parse_u64(need_value(arg));
    } else if (arg == "--help" || arg == "-h") {
      usage(argv[0]);
      return 0;
    } else {
      std::cerr << "unknown argument: " << arg << "\n";
      usage(argv[0]);
      return 2;
    }
  }

  if (output.empty()) {
    usage(argv[0]);
    return 2;
  }

  try {
    mdf::SyntheticFeedGenerator generator(cfg);
    const auto result = generator.write_file(output);
    std::cout << "wrote " << result.counts.total() << " messages to " << output
              << "\n";
    std::cout << "A=" << result.counts.add << " E=" << result.counts.execute
              << " X=" << result.counts.cancel << " D=" << result.counts.del
              << " U=" << result.counts.replace << " P=" << result.counts.trade
              << " active=" << result.final_active_orders << "\n";
  } catch (const std::exception& ex) {
    std::cerr << "feedgen: " << ex.what() << "\n";
    return 1;
  }

  return 0;
}
