#pragma once

#include "mdf/flat_hash.hpp"
#include "mdf/itch.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mdf {

struct Level {
  std::uint32_t price = 0;
  std::uint64_t shares = 0;

  friend bool operator==(const Level&, const Level&) = default;
};

struct Bbo {
  Level bid;
  Level ask;

  friend bool operator==(const Bbo&, const Bbo&) = default;
};

struct BookConfig {
  std::size_t expected_orders = 1'000'000;
  std::size_t expected_symbols = 64;
  std::size_t expected_levels_per_side = 512;
  std::size_t top_levels = 5;
};

inline constexpr std::size_t kMaxCachedTopLevels = 10;

struct TopLevelsView {
  const Level* bids = nullptr;
  std::size_t bid_count = 0;
  const Level* asks = nullptr;
  std::size_t ask_count = 0;
};

[[nodiscard]] inline bool is_buy(char side) noexcept {
  return side == static_cast<char>(itch::Side::Buy);
}

[[nodiscard]] inline bool better_price(char side, std::uint32_t a,
                                       std::uint32_t b) noexcept {
  return is_buy(side) ? a > b : a < b;
}

[[nodiscard]] inline bool better_or_equal_price(char side, std::uint32_t a,
                                                std::uint32_t b) noexcept {
  return is_buy(side) ? a >= b : a <= b;
}

struct OrderState {
  std::uint64_t ref = 0;
  itch::Symbol symbol = 0;
  char side = static_cast<char>(itch::Side::Buy);
  std::uint32_t shares = 0;
  std::uint32_t price = 0;
  bool active = false;
};

class OptimizedOrderBook {
  struct FastSymbolBook;

 public:
  explicit OptimizedOrderBook(BookConfig cfg = {})
      : cfg_(cfg),
        top_depth_(std::clamp<std::size_t>(cfg.top_levels, 1, kMaxCachedTopLevels)),
        orders_(cfg.expected_orders),
        symbol_index_(cfg.expected_symbols) {
    books_.reserve(cfg.expected_symbols);
  }

  void reserve_symbol(itch::Symbol symbol) { (void)get_symbol_book(symbol); }

  void apply(const itch::AddOrder& msg) {
    const auto ref = itch::load_be(msg.order_ref);
    const auto symbol = itch::symbol_key(msg.stock);
    const auto shares = static_cast<std::uint32_t>(itch::load_be(msg.shares));
    const auto price = static_cast<std::uint32_t>(itch::load_be(msg.price));
    const char side = msg.side;

    orders_.insert_or_assign(ref, OrderState {ref, symbol, side, shares, price, true});
    adjust_level(get_symbol_book(symbol), side, price, static_cast<std::int64_t>(shares));
  }

  void apply(const itch::Execute& msg) {
    reduce_order(itch::load_be(msg.order_ref),
                 static_cast<std::uint32_t>(itch::load_be(msg.executed_shares)));
  }

  void apply(const itch::Cancel& msg) {
    reduce_order(itch::load_be(msg.order_ref),
                 static_cast<std::uint32_t>(itch::load_be(msg.canceled_shares)));
  }

  void apply(const itch::Delete& msg) {
    OrderState* order = orders_.find(itch::load_be(msg.order_ref));
    if (order == nullptr || !order->active) {
      return;
    }
    adjust_level(get_symbol_book(order->symbol), order->side, order->price,
                 -static_cast<std::int64_t>(order->shares));
    order->shares = 0;
    order->active = false;
  }

  void apply(const itch::Replace& msg) {
    OrderState* old_order = orders_.find(itch::load_be(msg.old_order_ref));
    if (old_order == nullptr || !old_order->active) {
      return;
    }

    const itch::Symbol symbol = old_order->symbol;
    const char side = old_order->side;
    FastSymbolBook& book = get_symbol_book(symbol);
    adjust_level(book, side, old_order->price,
                 -static_cast<std::int64_t>(old_order->shares));
    old_order->shares = 0;
    old_order->active = false;

    const auto new_ref = itch::load_be(msg.new_order_ref);
    const auto new_shares = static_cast<std::uint32_t>(itch::load_be(msg.shares));
    const auto new_price = static_cast<std::uint32_t>(itch::load_be(msg.price));
    orders_.insert_or_assign(
        new_ref, OrderState {new_ref, symbol, side, new_shares, new_price, true});
    adjust_level(book, side, new_price, static_cast<std::int64_t>(new_shares));
  }

  void apply(const itch::Trade&) noexcept {
    // ITCH non-cross trade messages represent non-displayed liquidity in this
    // simplified feed, so they are observable prints but do not mutate depth.
  }

  [[nodiscard]] Bbo bbo(itch::Symbol symbol) const noexcept {
    const auto* index = symbol_index_.find(symbol);
    if (index == nullptr) {
      return {};
    }
    const FastSymbolBook& book = books_[*index];
    return {book.best_bid, book.best_ask};
  }

  [[nodiscard]] TopLevelsView top_levels(itch::Symbol symbol) const noexcept {
    const auto* index = symbol_index_.find(symbol);
    if (index == nullptr) {
      return {};
    }
    const FastSymbolBook& book = books_[*index];
    return {book.top_bids.data(), book.top_bid_count, book.top_asks.data(),
            book.top_ask_count};
  }

  [[nodiscard]] std::vector<Level> levels(itch::Symbol symbol, char side) const {
    std::vector<Level> out;
    const auto* index = symbol_index_.find(symbol);
    if (index == nullptr) {
      return out;
    }
    const FastSymbolBook& book = books_[*index];
    const auto& src = is_buy(side) ? book.bids : book.asks;
    out.reserve(src.size());
    for (const Level& level : src) {
      if (level.shares != 0) {
        out.push_back(level);
      }
    }
    sort_levels(out, side);
    return out;
  }

  [[nodiscard]] std::size_t symbol_count() const noexcept { return books_.size(); }
  [[nodiscard]] std::size_t order_slots() const noexcept { return orders_.capacity(); }

 private:
  struct FastSymbolBook {
    explicit FastSymbolBook(std::size_t reserve_per_side = 512)
        : bid_index(reserve_per_side), ask_index(reserve_per_side) {
      bids.reserve(reserve_per_side);
      asks.reserve(reserve_per_side);
    }

    FlatHashMap<std::uint32_t, std::uint32_t> bid_index;
    FlatHashMap<std::uint32_t, std::uint32_t> ask_index;
    std::vector<Level> bids;
    std::vector<Level> asks;
    Level best_bid;
    Level best_ask;
    std::array<Level, kMaxCachedTopLevels> top_bids {};
    std::array<Level, kMaxCachedTopLevels> top_asks {};
    std::uint8_t top_bid_count = 0;
    std::uint8_t top_ask_count = 0;
  };

  [[nodiscard]] FastSymbolBook& get_symbol_book(itch::Symbol symbol) {
    if (auto* index = symbol_index_.find(symbol); index != nullptr) {
      return books_[*index];
    }
    if (books_.size() > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
      throw std::overflow_error("too many symbols");
    }
    const auto index = static_cast<std::uint32_t>(books_.size());
    books_.emplace_back(cfg_.expected_levels_per_side);
    symbol_index_.insert_or_assign(symbol, index);
    return books_.back();
  }

  [[nodiscard]] static std::vector<Level>& side_levels(FastSymbolBook& book,
                                                       char side) noexcept {
    return is_buy(side) ? book.bids : book.asks;
  }

  [[nodiscard]] static FlatHashMap<std::uint32_t, std::uint32_t>& side_index(
      FastSymbolBook& book, char side) noexcept {
    return is_buy(side) ? book.bid_index : book.ask_index;
  }

  [[nodiscard]] static Level& side_best(FastSymbolBook& book, char side) noexcept {
    return is_buy(side) ? book.best_bid : book.best_ask;
  }

  [[nodiscard]] static std::array<Level, kMaxCachedTopLevels>& side_top(
      FastSymbolBook& book, char side) noexcept {
    return is_buy(side) ? book.top_bids : book.top_asks;
  }

  [[nodiscard]] static std::uint8_t& side_top_count(FastSymbolBook& book,
                                                    char side) noexcept {
    return is_buy(side) ? book.top_bid_count : book.top_ask_count;
  }

  [[nodiscard]] Level& get_level(FastSymbolBook& book, char side,
                                 std::uint32_t price) {
    auto& levels = side_levels(book, side);
    auto& index = side_index(book, side);
    if (auto* found = index.find(price); found != nullptr) {
      return levels[*found];
    }
    if (levels.size() > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
      throw std::overflow_error("too many price levels");
    }
    const auto new_index = static_cast<std::uint32_t>(levels.size());
    levels.push_back(Level {price, 0});
    index.insert_or_assign(price, new_index);
    return levels.back();
  }

  void reduce_order(std::uint64_t ref, std::uint32_t qty) {
    OrderState* order = orders_.find(ref);
    if (order == nullptr || !order->active) {
      return;
    }
    const std::uint32_t applied = std::min(order->shares, qty);
    if (applied == 0) {
      return;
    }
    adjust_level(get_symbol_book(order->symbol), order->side, order->price,
                 -static_cast<std::int64_t>(applied));
    order->shares -= applied;
    if (order->shares == 0) {
      order->active = false;
    }
  }

  void adjust_level(FastSymbolBook& book, char side, std::uint32_t price,
                    std::int64_t delta) {
    Level& level = get_level(book, side, price);
    const std::uint64_t before = level.shares;
    const bool was_top = top_contains(book, side, price);

    if (delta >= 0) {
      level.shares += static_cast<std::uint64_t>(delta);
    } else {
      const auto remove = static_cast<std::uint64_t>(-delta);
      level.shares = remove >= level.shares ? 0 : level.shares - remove;
    }

    Level& best = side_best(book, side);
    if (level.shares != 0 &&
        (best.shares == 0 || better_price(side, price, best.price))) {
      best = level;
    } else if (best.price == price) {
      best = level.shares == 0 ? Level {} : level;
    }

    bool refresh = was_top || side_top_count(book, side) < top_depth_;
    if (level.shares > before) {
      const auto& top = side_top(book, side);
      const auto count = side_top_count(book, side);
      if (count == 0 || count < top_depth_ ||
          better_or_equal_price(side, price, top[count - 1].price)) {
        refresh = true;
      }
    }
    if (best.shares == 0 && before != 0 && level.shares == 0) {
      refresh = true;
    }
    if (refresh) {
      refresh_top(book, side);
    }
  }

  [[nodiscard]] bool top_contains(const FastSymbolBook& book, char side,
                                  std::uint32_t price) const noexcept {
    const auto& top = is_buy(side) ? book.top_bids : book.top_asks;
    const std::size_t count = is_buy(side) ? book.top_bid_count : book.top_ask_count;
    for (std::size_t i = 0; i < count; ++i) {
      if (top[i].price == price) {
        return true;
      }
    }
    return false;
  }

  void refresh_top(FastSymbolBook& book, char side) {
    auto& top = side_top(book, side);
    auto& count = side_top_count(book, side);
    top.fill(Level {});
    count = 0;

    for (const Level& level : side_levels(book, side)) {
      if (level.shares == 0) {
        continue;
      }
      if (count < top_depth_) {
        top[count++] = level;
      } else if (!better_price(side, level.price, top[count - 1].price)) {
        continue;
      } else {
        top[count - 1] = level;
      }

      for (std::size_t i = count - 1; i > 0; --i) {
        if (!better_price(side, top[i].price, top[i - 1].price)) {
          break;
        }
        std::swap(top[i], top[i - 1]);
      }
    }

    side_best(book, side) = count == 0 ? Level {} : top[0];
  }

  static void sort_levels(std::vector<Level>& levels, char side) {
    std::sort(levels.begin(), levels.end(), [side](const Level& a, const Level& b) {
      return better_price(side, a.price, b.price);
    });
  }

  BookConfig cfg_;
  std::size_t top_depth_;
  FlatHashMap<std::uint64_t, OrderState> orders_;
  FlatHashMap<itch::Symbol, std::uint32_t> symbol_index_;
  std::vector<FastSymbolBook> books_;
};

class ReferenceOrderBook {
 public:
  void apply(const itch::AddOrder& msg) {
    const auto ref = itch::load_be(msg.order_ref);
    const auto symbol = itch::symbol_key(msg.stock);
    const auto shares = static_cast<std::uint32_t>(itch::load_be(msg.shares));
    const auto price = static_cast<std::uint32_t>(itch::load_be(msg.price));
    const char side = msg.side;

    orders_[ref] = OrderState {ref, symbol, side, shares, price, true};
    add_level(symbols_[symbol], side, price, shares);
  }

  void apply(const itch::Execute& msg) {
    reduce_order(itch::load_be(msg.order_ref),
                 static_cast<std::uint32_t>(itch::load_be(msg.executed_shares)));
  }

  void apply(const itch::Cancel& msg) {
    reduce_order(itch::load_be(msg.order_ref),
                 static_cast<std::uint32_t>(itch::load_be(msg.canceled_shares)));
  }

  void apply(const itch::Delete& msg) {
    auto it = orders_.find(itch::load_be(msg.order_ref));
    if (it == orders_.end() || !it->second.active) {
      return;
    }
    OrderState order = it->second;
    sub_level(symbols_[order.symbol], order.side, order.price, order.shares);
    orders_.erase(it);
  }

  void apply(const itch::Replace& msg) {
    auto it = orders_.find(itch::load_be(msg.old_order_ref));
    if (it == orders_.end() || !it->second.active) {
      return;
    }

    OrderState order = it->second;
    sub_level(symbols_[order.symbol], order.side, order.price, order.shares);
    orders_.erase(it);

    const auto new_ref = itch::load_be(msg.new_order_ref);
    const auto new_shares = static_cast<std::uint32_t>(itch::load_be(msg.shares));
    const auto new_price = static_cast<std::uint32_t>(itch::load_be(msg.price));
    orders_[new_ref] =
        OrderState {new_ref, order.symbol, order.side, new_shares, new_price, true};
    add_level(symbols_[order.symbol], order.side, new_price, new_shares);
  }

  void apply(const itch::Trade&) noexcept {}

  [[nodiscard]] Bbo bbo(itch::Symbol symbol) const noexcept {
    const auto it = symbols_.find(symbol);
    if (it == symbols_.end()) {
      return {};
    }
    Bbo out;
    if (!it->second.bids.empty()) {
      out.bid = {it->second.bids.begin()->first, it->second.bids.begin()->second};
    }
    if (!it->second.asks.empty()) {
      out.ask = {it->second.asks.begin()->first, it->second.asks.begin()->second};
    }
    return out;
  }

  [[nodiscard]] std::vector<Level> levels(itch::Symbol symbol, char side) const {
    std::vector<Level> out;
    const auto it = symbols_.find(symbol);
    if (it == symbols_.end()) {
      return out;
    }
    if (is_buy(side)) {
      out.reserve(it->second.bids.size());
      for (const auto& [price, shares] : it->second.bids) {
        out.push_back({price, shares});
      }
    } else {
      out.reserve(it->second.asks.size());
      for (const auto& [price, shares] : it->second.asks) {
        out.push_back({price, shares});
      }
    }
    return out;
  }

 private:
  struct RefSymbolBook {
    std::map<std::uint32_t, std::uint64_t, std::greater<>> bids;
    std::map<std::uint32_t, std::uint64_t> asks;
  };

  static void add_level(RefSymbolBook& book, char side, std::uint32_t price,
                        std::uint32_t shares) {
    if (is_buy(side)) {
      book.bids[price] += shares;
    } else {
      book.asks[price] += shares;
    }
  }

  static void sub_level(RefSymbolBook& book, char side, std::uint32_t price,
                        std::uint32_t shares) {
    if (is_buy(side)) {
      auto it = book.bids.find(price);
      if (it == book.bids.end()) {
        return;
      }
      if (shares >= it->second) {
        book.bids.erase(it);
      } else {
        it->second -= shares;
      }
    } else {
      auto it = book.asks.find(price);
      if (it == book.asks.end()) {
        return;
      }
      if (shares >= it->second) {
        book.asks.erase(it);
      } else {
        it->second -= shares;
      }
    }
  }

  void reduce_order(std::uint64_t ref, std::uint32_t qty) {
    auto it = orders_.find(ref);
    if (it == orders_.end() || !it->second.active) {
      return;
    }
    OrderState& order = it->second;
    const std::uint32_t applied = std::min(order.shares, qty);
    if (applied == 0) {
      return;
    }
    sub_level(symbols_[order.symbol], order.side, order.price, applied);
    order.shares -= applied;
    if (order.shares == 0) {
      orders_.erase(it);
    }
  }

  std::unordered_map<std::uint64_t, OrderState> orders_;
  std::unordered_map<itch::Symbol, RefSymbolBook> symbols_;
};

template <typename Book, typename Msg>
inline void apply(Book& book, const Msg& msg) {
  book.apply(msg);
}

}  // namespace mdf
