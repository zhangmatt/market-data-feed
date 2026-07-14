#include "mdf/generator.hpp"
#include "mdf/itch.hpp"
#include "mdf/mmap_file.hpp"
#include "tests/test_common.hpp"

#include <cctype>
#include <cstdint>
#include <iostream>
#include <type_traits>
#include <vector>

namespace {

template <typename Msg>
void validate_message(const Msg& msg) {
  using T = std::remove_cvref_t<Msg>;
  if constexpr (std::is_same_v<T, mdf::itch::AddOrder>) {
    MDF_REQUIRE(msg.header.type == 'A');
    MDF_REQUIRE(msg.side == 'B' || msg.side == 'S');
    MDF_REQUIRE(mdf::itch::load_be(msg.order_ref) != 0);
    MDF_REQUIRE(mdf::itch::load_be(msg.shares) != 0);
    MDF_REQUIRE(mdf::itch::load_be(msg.price) != 0);
    for (char c : msg.stock) {
      MDF_REQUIRE(std::isprint(static_cast<unsigned char>(c)) != 0);
    }
  } else if constexpr (std::is_same_v<T, mdf::itch::Execute>) {
    MDF_REQUIRE(msg.header.type == 'E');
    MDF_REQUIRE(mdf::itch::load_be(msg.order_ref) != 0);
    MDF_REQUIRE(mdf::itch::load_be(msg.executed_shares) != 0);
    MDF_REQUIRE(mdf::itch::load_be(msg.match_number) != 0);
  } else if constexpr (std::is_same_v<T, mdf::itch::Cancel>) {
    MDF_REQUIRE(msg.header.type == 'X');
    MDF_REQUIRE(mdf::itch::load_be(msg.order_ref) != 0);
    MDF_REQUIRE(mdf::itch::load_be(msg.canceled_shares) != 0);
  } else if constexpr (std::is_same_v<T, mdf::itch::Delete>) {
    MDF_REQUIRE(msg.header.type == 'D');
    MDF_REQUIRE(mdf::itch::load_be(msg.order_ref) != 0);
  } else if constexpr (std::is_same_v<T, mdf::itch::Replace>) {
    MDF_REQUIRE(msg.header.type == 'U');
    MDF_REQUIRE(mdf::itch::load_be(msg.old_order_ref) != 0);
    MDF_REQUIRE(mdf::itch::load_be(msg.new_order_ref) != 0);
    MDF_REQUIRE(mdf::itch::load_be(msg.shares) != 0);
    MDF_REQUIRE(mdf::itch::load_be(msg.price) != 0);
  } else if constexpr (std::is_same_v<T, mdf::itch::Trade>) {
    MDF_REQUIRE(msg.header.type == 'P');
    MDF_REQUIRE(msg.side == 'B' || msg.side == 'S');
    MDF_REQUIRE(mdf::itch::load_be(msg.order_ref) != 0);
    MDF_REQUIRE(mdf::itch::load_be(msg.shares) != 0);
    MDF_REQUIRE(mdf::itch::load_be(msg.price) != 0);
    MDF_REQUIRE(mdf::itch::load_be(msg.match_number) != 0);
  }
}

}  // namespace

int main() {
  try {
    const auto path = temp_feed_path("mdf_parser_roundtrip.itch");
    mdf::SyntheticFeedGenerator generator({.messages = 50'000, .symbols = 8, .seed = 42});
    const auto generated = generator.write_file(path.string());

    mdf::MMapFile mmap(path.string());
    mdf::itch::MessageCounts parsed;
    const auto result = mdf::itch::parse_buffer(mmap.bytes(), [&](const auto& msg) {
      parsed.bump(msg.header.type);
      validate_message(msg);
    });

    MDF_REQUIRE(result.error == mdf::itch::ParseError::None);
    MDF_REQUIRE(result.messages == generated.counts.total());
    MDF_REQUIRE(parsed.add == generated.counts.add);
    MDF_REQUIRE(parsed.execute == generated.counts.execute);
    MDF_REQUIRE(parsed.cancel == generated.counts.cancel);
    MDF_REQUIRE(parsed.del == generated.counts.del);
    MDF_REQUIRE(parsed.replace == generated.counts.replace);
    MDF_REQUIRE(parsed.trade == generated.counts.trade);
    MDF_REQUIRE(parsed.add > 0);
    MDF_REQUIRE(parsed.execute > 0);
    MDF_REQUIRE(parsed.cancel > 0);
    MDF_REQUIRE(parsed.del > 0);
    MDF_REQUIRE(parsed.replace > 0);
    MDF_REQUIRE(parsed.trade > 0);

    std::vector<std::byte> zero_len(2);
    mdf::itch::store_len(zero_len.data(), 0);
    const auto zero_len_result =
        mdf::itch::parse_buffer(std::span<const std::byte>(zero_len), [](const auto&) {});
    MDF_REQUIRE(zero_len_result.error == mdf::itch::ParseError::BadLength);

    std::vector<std::byte> unknown_type(3);
    mdf::itch::store_len(unknown_type.data(), 1);
    unknown_type[2] = static_cast<std::byte>('?');
    const auto unknown_type_result =
        mdf::itch::parse_buffer(std::span<const std::byte>(unknown_type), [](const auto&) {});
    MDF_REQUIRE(unknown_type_result.error == mdf::itch::ParseError::UnknownType);

    std::vector<std::byte> truncated(2);
    mdf::itch::store_len(truncated.data(), sizeof(mdf::itch::AddOrder));
    const auto truncated_result =
        mdf::itch::parse_buffer(std::span<const std::byte>(truncated), [](const auto&) {});
    MDF_REQUIRE(truncated_result.error == mdf::itch::ParseError::TruncatedPayload);

    std::cout << "test_parser: ok, messages=" << parsed.total() << "\n";
  } catch (const std::exception& ex) {
    std::cerr << "test_parser: " << ex.what() << "\n";
    return 1;
  }
  return 0;
}
