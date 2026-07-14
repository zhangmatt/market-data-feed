#include "mdf/book.hpp"
#include "mdf/generator.hpp"
#include "mdf/itch.hpp"
#include "mdf/mmap_file.hpp"
#include "mdf/spsc_ring.hpp"
#include "tests/test_common.hpp"

#include <exception>
#include <iostream>
#include <sstream>
#include <vector>

namespace {

void require_equal_levels(const std::vector<mdf::Level>& fast,
                          const std::vector<mdf::Level>& ref,
                          std::uint32_t symbol_id, char side,
                          std::uint64_t message_index) {
  if (fast == ref) {
    return;
  }
  std::ostringstream oss;
  oss << "level mismatch symbol=" << symbol_id << " side=" << side
      << " message=" << message_index << " fast=" << fast.size()
      << " ref=" << ref.size();
  throw std::runtime_error(oss.str());
}

void compare_books(const mdf::OptimizedOrderBook& fast,
                   const mdf::ReferenceOrderBook& ref,
                   std::uint32_t symbol_count, std::uint64_t message_index) {
  for (std::uint32_t id = 0; id < symbol_count; ++id) {
    const auto symbol = test_symbol(id);
    const auto fast_bbo = fast.bbo(symbol);
    const auto ref_bbo = ref.bbo(symbol);
    if (!(fast_bbo == ref_bbo)) {
      std::ostringstream oss;
      oss << "BBO mismatch symbol=" << id << " message=" << message_index
          << " fast_bid=" << fast_bbo.bid.price << "/" << fast_bbo.bid.shares
          << " ref_bid=" << ref_bbo.bid.price << "/" << ref_bbo.bid.shares
          << " fast_ask=" << fast_bbo.ask.price << "/" << fast_bbo.ask.shares
          << " ref_ask=" << ref_bbo.ask.price << "/" << ref_bbo.ask.shares;
      throw std::runtime_error(oss.str());
    }

    require_equal_levels(
        fast.levels(symbol, static_cast<char>(mdf::itch::Side::Buy)),
        ref.levels(symbol, static_cast<char>(mdf::itch::Side::Buy)), id, 'B',
        message_index);
    require_equal_levels(
        fast.levels(symbol, static_cast<char>(mdf::itch::Side::Sell)),
        ref.levels(symbol, static_cast<char>(mdf::itch::Side::Sell)), id, 'S',
        message_index);

    const auto top = fast.top_levels(symbol);
    if (top.bid_count != 0) {
      MDF_REQUIRE(top.bids[0] == fast_bbo.bid);
    }
    if (top.ask_count != 0) {
      MDF_REQUIRE(top.asks[0] == fast_bbo.ask);
    }
  }
}

void test_spsc_ring() {
  mdf::SpscRing<int> ring(4);
  MDF_REQUIRE(ring.try_push(1));
  MDF_REQUIRE(ring.try_push(2));
  int value = 0;
  MDF_REQUIRE(ring.try_pop(value));
  MDF_REQUIRE(value == 1);
  MDF_REQUIRE(ring.try_pop(value));
  MDF_REQUIRE(value == 2);
  MDF_REQUIRE(!ring.try_pop(value));
}

}  // namespace

int main() {
  try {
    constexpr std::uint32_t kSymbols = 12;
    const auto path = temp_feed_path("mdf_book_diff.itch");
    mdf::SyntheticFeedGenerator generator({.messages = 120'000, .symbols = kSymbols, .seed = 7});
    const auto generated = generator.write_file(path.string());

    mdf::MMapFile mmap(path.string());
    mdf::BookConfig cfg;
    cfg.expected_orders = static_cast<std::size_t>(generated.counts.total() + 1024);
    cfg.expected_symbols = kSymbols;
    cfg.expected_levels_per_side = 512;
    cfg.top_levels = 5;

    mdf::OptimizedOrderBook fast(cfg);
    mdf::ReferenceOrderBook ref;
    std::uint64_t applied = 0;

    const auto result = mdf::itch::parse_buffer(mmap.bytes(), [&](const auto& msg) {
      fast.apply(msg);
      ref.apply(msg);
      ++applied;
      if ((applied & 1023U) == 0) {
        compare_books(fast, ref, kSymbols, applied);
      }
    });

    MDF_REQUIRE(result.error == mdf::itch::ParseError::None);
    MDF_REQUIRE(applied == generated.counts.total());
    compare_books(fast, ref, kSymbols, applied);
    test_spsc_ring();

    std::cout << "test_book: ok, messages=" << applied << "\n";
  } catch (const std::exception& ex) {
    std::cerr << "test_book: " << ex.what() << "\n";
    return 1;
  }
  return 0;
}
