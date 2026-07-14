#pragma once

#include "mdf/itch.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace mdf {

struct GeneratorConfig {
  std::uint64_t messages = 1'000'000;
  std::uint32_t symbols = 16;
  std::uint64_t seed = 0x5eed1234ULL;
};

struct GeneratorResult {
  itch::MessageCounts counts;
  std::uint64_t final_active_orders = 0;
};

class SyntheticFeedGenerator {
 public:
  explicit SyntheticFeedGenerator(GeneratorConfig cfg) : cfg_(cfg), rng_(cfg.seed) {
    if (cfg_.symbols == 0) {
      throw std::invalid_argument("symbols must be positive");
    }
  }

  GeneratorResult write_file(std::string_view path) {
    std::ofstream out(std::string(path), std::ios::binary | std::ios::trunc);
    if (!out) {
      throw std::runtime_error("failed to open output file");
    }

    active_.clear();
    active_.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(
        cfg_.messages, 2'000'000ULL)));

    GeneratorResult result;
    write_seed_sequence(out, result.counts);

    while (result.counts.total() < cfg_.messages) {
      const std::uint32_t draw = uniform(0, 99);
      if (active_.empty() || draw < 43) {
        write_add(out, result.counts);
      } else if (draw < 58) {
        write_execute(out, result.counts);
      } else if (draw < 73) {
        write_cancel(out, result.counts);
      } else if (draw < 84) {
        write_replace(out, result.counts);
      } else if (draw < 94) {
        write_delete(out, result.counts);
      } else {
        write_trade(out, result.counts);
      }
    }

    result.final_active_orders = active_.size();
    return result;
  }

 private:
  struct ActiveOrder {
    std::uint64_t ref = 0;
    std::uint32_t symbol_id = 0;
    char side = static_cast<char>(itch::Side::Buy);
    std::uint32_t shares = 0;
    std::uint32_t price = 0;
  };

  [[nodiscard]] std::uint32_t uniform(std::uint32_t lo, std::uint32_t hi) {
    std::uniform_int_distribution<std::uint32_t> dist(lo, hi);
    return dist(rng_);
  }

  [[nodiscard]] std::uint64_t next_ref() noexcept { return next_order_ref_++; }
  [[nodiscard]] std::uint64_t next_match() noexcept { return next_match_number_++; }
  [[nodiscard]] std::uint64_t next_ts() noexcept { return timestamp_ns_ += 80; }

  [[nodiscard]] std::string symbol_name(std::uint32_t symbol_id) const {
    char buf[9] {};
    const auto n = std::snprintf(buf, sizeof(buf), "SYM%05u", symbol_id);
    return std::string(buf, buf + std::min(n, 8));
  }

  [[nodiscard]] std::uint32_t base_price(std::uint32_t symbol_id) const noexcept {
    return 10'0000U + symbol_id * 1'000U;
  }

  [[nodiscard]] std::uint32_t random_price(std::uint32_t symbol_id,
                                           char side) {
    const std::uint32_t mid = base_price(symbol_id);
    const std::uint32_t offset = uniform(1, 120);
    if (side == static_cast<char>(itch::Side::Buy)) {
      return mid - offset;
    }
    return mid + offset;
  }

  [[nodiscard]] std::uint32_t random_shares() { return (uniform(1, 40) * 100U); }

  template <typename Msg>
  void fill_header(Msg& msg, itch::MessageType type, std::uint32_t symbol_id) {
    msg.header.type = static_cast<char>(type);
    itch::store_be(msg.header.stock_locate, symbol_id + 1);
    itch::store_be(msg.header.tracking_number, tracking_number_++);
    itch::store_be(msg.header.timestamp_ns, next_ts());
  }

  template <typename Msg>
  void write_record(std::ofstream& out, const Msg& msg) {
    std::array<std::byte, 2> len {};
    itch::store_len(len.data(), sizeof(Msg));
    out.write(reinterpret_cast<const char*>(len.data()), len.size());
    out.write(reinterpret_cast<const char*>(&msg), sizeof(Msg));
    if (!out) {
      throw std::runtime_error("failed while writing feed");
    }
  }

  void write_seed_sequence(std::ofstream& out, itch::MessageCounts& counts) {
    if (cfg_.messages == 0) {
      return;
    }
    write_add(out, counts, 0, static_cast<char>(itch::Side::Buy), 2'000, 99'995);
    if (counts.total() >= cfg_.messages) return;
    write_add(out, counts, 0, static_cast<char>(itch::Side::Sell), 1'500, 100'005);
    if (counts.total() >= cfg_.messages) return;
    write_execute(out, counts, 0, 500);
    if (counts.total() >= cfg_.messages) return;
    write_cancel(out, counts, 0, 300);
    if (counts.total() >= cfg_.messages) return;
    write_replace(out, counts, 0, 2'200, 99'990);
    if (counts.total() >= cfg_.messages) return;
    write_trade(out, counts);
    if (counts.total() >= cfg_.messages) return;
    if (!active_.empty()) {
      write_delete(out, counts, active_.size() - 1);
    }
  }

  void write_add(std::ofstream& out, itch::MessageCounts& counts) {
    const std::uint32_t symbol_id = uniform(0, cfg_.symbols - 1);
    const char side = uniform(0, 1) == 0 ? static_cast<char>(itch::Side::Buy)
                                         : static_cast<char>(itch::Side::Sell);
    write_add(out, counts, symbol_id, side, random_shares(),
              random_price(symbol_id, side));
  }

  void write_add(std::ofstream& out, itch::MessageCounts& counts,
                 std::uint32_t symbol_id, char side, std::uint32_t shares,
                 std::uint32_t price) {
    itch::AddOrder msg {};
    fill_header(msg, itch::MessageType::AddOrder, symbol_id);
    const std::uint64_t ref = next_ref();
    itch::store_be(msg.order_ref, ref);
    msg.side = side;
    itch::store_be(msg.shares, shares);
    const std::string sym = symbol_name(symbol_id);
    itch::set_stock(msg.stock, sym);
    itch::store_be(msg.price, price);
    write_record(out, msg);
    counts.bump(msg.header.type);
    active_.push_back({ref, symbol_id, side, shares, price});
  }

  void write_execute(std::ofstream& out, itch::MessageCounts& counts) {
    write_execute(out, counts, uniform(0, static_cast<std::uint32_t>(active_.size() - 1)), 0);
  }

  void write_execute(std::ofstream& out, itch::MessageCounts& counts,
                     std::size_t index, std::uint32_t forced_shares) {
    ActiveOrder& order = active_[index];
    const std::uint32_t shares =
        forced_shares != 0 ? std::min(forced_shares, order.shares)
                           : std::min(order.shares, uniform(1, std::max(1U, order.shares / 100U)) * 100U);

    itch::Execute msg {};
    fill_header(msg, itch::MessageType::Execute, order.symbol_id);
    itch::store_be(msg.order_ref, order.ref);
    itch::store_be(msg.executed_shares, shares);
    itch::store_be(msg.match_number, next_match());
    write_record(out, msg);
    counts.bump(msg.header.type);
    reduce_or_remove(index, shares);
  }

  void write_cancel(std::ofstream& out, itch::MessageCounts& counts) {
    write_cancel(out, counts, uniform(0, static_cast<std::uint32_t>(active_.size() - 1)), 0);
  }

  void write_cancel(std::ofstream& out, itch::MessageCounts& counts,
                    std::size_t index, std::uint32_t forced_shares) {
    ActiveOrder& order = active_[index];
    const std::uint32_t shares =
        forced_shares != 0 ? std::min(forced_shares, order.shares)
                           : std::min(order.shares, uniform(1, std::max(1U, order.shares / 100U)) * 100U);

    itch::Cancel msg {};
    fill_header(msg, itch::MessageType::Cancel, order.symbol_id);
    itch::store_be(msg.order_ref, order.ref);
    itch::store_be(msg.canceled_shares, shares);
    write_record(out, msg);
    counts.bump(msg.header.type);
    reduce_or_remove(index, shares);
  }

  void write_delete(std::ofstream& out, itch::MessageCounts& counts) {
    write_delete(out, counts, uniform(0, static_cast<std::uint32_t>(active_.size() - 1)));
  }

  void write_delete(std::ofstream& out, itch::MessageCounts& counts,
                    std::size_t index) {
    ActiveOrder order = active_[index];
    itch::Delete msg {};
    fill_header(msg, itch::MessageType::Delete, order.symbol_id);
    itch::store_be(msg.order_ref, order.ref);
    write_record(out, msg);
    counts.bump(msg.header.type);
    remove_active(index);
  }

  void write_replace(std::ofstream& out, itch::MessageCounts& counts) {
    const std::size_t index = uniform(0, static_cast<std::uint32_t>(active_.size() - 1));
    ActiveOrder& order = active_[index];
    const std::int32_t px_delta =
        order.side == static_cast<char>(itch::Side::Buy)
            ? -static_cast<std::int32_t>(uniform(0, 10))
            : static_cast<std::int32_t>(uniform(0, 10));
    write_replace(out, counts, index, random_shares(),
                  static_cast<std::uint32_t>(static_cast<std::int32_t>(order.price) + px_delta));
  }

  void write_replace(std::ofstream& out, itch::MessageCounts& counts,
                     std::size_t index, std::uint32_t new_shares,
                     std::uint32_t new_price) {
    ActiveOrder& order = active_[index];
    const std::uint64_t new_ref = next_ref();

    itch::Replace msg {};
    fill_header(msg, itch::MessageType::Replace, order.symbol_id);
    itch::store_be(msg.old_order_ref, order.ref);
    itch::store_be(msg.new_order_ref, new_ref);
    itch::store_be(msg.shares, new_shares);
    itch::store_be(msg.price, new_price);
    write_record(out, msg);
    counts.bump(msg.header.type);

    order.ref = new_ref;
    order.shares = new_shares;
    order.price = new_price;
  }

  void write_trade(std::ofstream& out, itch::MessageCounts& counts) {
    const std::uint32_t symbol_id = uniform(0, cfg_.symbols - 1);
    const char side = uniform(0, 1) == 0 ? static_cast<char>(itch::Side::Buy)
                                         : static_cast<char>(itch::Side::Sell);
    itch::Trade msg {};
    fill_header(msg, itch::MessageType::Trade, symbol_id);
    itch::store_be(msg.order_ref, next_ref());
    msg.side = side;
    itch::store_be(msg.shares, random_shares());
    const std::string sym = symbol_name(symbol_id);
    itch::set_stock(msg.stock, sym);
    itch::store_be(msg.price, random_price(symbol_id, side));
    itch::store_be(msg.match_number, next_match());
    write_record(out, msg);
    counts.bump(msg.header.type);
  }

  void reduce_or_remove(std::size_t index, std::uint32_t shares) {
    ActiveOrder& order = active_[index];
    if (shares >= order.shares) {
      remove_active(index);
      return;
    }
    order.shares -= shares;
  }

  void remove_active(std::size_t index) {
    active_[index] = active_.back();
    active_.pop_back();
  }

  GeneratorConfig cfg_;
  std::mt19937_64 rng_;
  std::vector<ActiveOrder> active_;
  std::uint64_t next_order_ref_ = 1;
  std::uint64_t next_match_number_ = 1'000'000;
  std::uint64_t timestamp_ns_ = 34'200'000'000'000ULL;
  std::uint16_t tracking_number_ = 1;
};

}  // namespace mdf
