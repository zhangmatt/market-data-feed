#pragma once

#include "mdf/itch.hpp"

#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <string>

#define MDF_REQUIRE(expr)                                                       \
  do {                                                                          \
    if (!(expr)) {                                                              \
      std::ostringstream mdf_require_oss;                                       \
      mdf_require_oss << __FILE__ << ":" << __LINE__ << " requirement failed: " \
                      << #expr;                                                 \
      throw std::runtime_error(mdf_require_oss.str());                          \
    }                                                                           \
  } while (false)

inline std::filesystem::path temp_feed_path(const char* name) {
  return std::filesystem::temp_directory_path() / name;
}

inline mdf::itch::Symbol test_symbol(std::uint32_t id) {
  char stock[8];
  char buf[9] {};
  const auto n = std::snprintf(buf, sizeof(buf), "SYM%05u", id);
  mdf::itch::set_stock(stock, std::string_view(buf, static_cast<std::size_t>(n)));
  return mdf::itch::symbol_key(stock);
}
