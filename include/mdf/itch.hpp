#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

namespace mdf::itch {

// ITCH uses fixed-width, big-endian integer fields.  Keeping the bytes in
// explicit arrays lets the parser reinterpret mmap data as packed message views
// without performing unaligned integer loads on the hot path.
template <std::size_t N>
struct BeBytes {
  std::byte bytes[N]{};
};

using Be16 = BeBytes<2>;
using Be32 = BeBytes<4>;
using Be48 = BeBytes<6>;
using Be64 = BeBytes<8>;

template <std::size_t N>
[[nodiscard]] inline std::uint64_t load_be(const BeBytes<N>& field) noexcept {
  static_assert(N <= sizeof(std::uint64_t));
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < N; ++i) {
    value = (value << 8U) | static_cast<std::uint8_t>(field.bytes[i]);
  }
  return value;
}

template <std::size_t N>
inline void store_be(BeBytes<N>& field, std::uint64_t value) noexcept {
  static_assert(N <= sizeof(std::uint64_t));
  for (std::size_t i = 0; i < N; ++i) {
    const auto shift = static_cast<unsigned>((N - 1U - i) * 8U);
    field.bytes[i] = static_cast<std::byte>((value >> shift) & 0xffU);
  }
}

[[nodiscard]] inline std::uint16_t load_len(const std::byte* p) noexcept {
  return static_cast<std::uint16_t>(
      (static_cast<std::uint16_t>(p[0]) << 8U) |
      static_cast<std::uint16_t>(p[1]));
}

inline void store_len(std::byte* p, std::uint16_t value) noexcept {
  p[0] = static_cast<std::byte>((value >> 8U) & 0xffU);
  p[1] = static_cast<std::byte>(value & 0xffU);
}

using Symbol = std::uint64_t;

[[nodiscard]] inline Symbol symbol_key(const char stock[8]) noexcept {
  Symbol key = 0;
  std::memcpy(&key, stock, sizeof(key));
  return key;
}

inline void set_stock(char (&dst)[8], std::string_view symbol) noexcept {
  std::memset(dst, ' ', 8);
  const std::size_t n = symbol.size() < 8 ? symbol.size() : 8;
  std::memcpy(dst, symbol.data(), n);
}

[[nodiscard]] inline std::string symbol_to_string(Symbol symbol) {
  char buf[8];
  std::memcpy(buf, &symbol, sizeof(buf));
  std::size_t end = sizeof(buf);
  while (end > 0 && buf[end - 1] == ' ') {
    --end;
  }
  return std::string(buf, buf + end);
}

enum class MessageType : char {
  AddOrder = 'A',
  Execute = 'E',
  Cancel = 'X',
  Delete = 'D',
  Replace = 'U',
  Trade = 'P',
};

enum class Side : char {
  Buy = 'B',
  Sell = 'S',
};

#if defined(__GNUC__) || defined(__clang__)
#define MDF_PACKED __attribute__((packed))
#else
#define MDF_PACKED
#pragma pack(push, 1)
#endif

struct MDF_PACKED MessageHeader {
  char type;
  Be16 stock_locate;
  Be16 tracking_number;
  Be48 timestamp_ns;
};

struct MDF_PACKED AddOrder {
  MessageHeader header;
  Be64 order_ref;
  char side;
  Be32 shares;
  char stock[8];
  Be32 price;
};

struct MDF_PACKED Execute {
  MessageHeader header;
  Be64 order_ref;
  Be32 executed_shares;
  Be64 match_number;
};

struct MDF_PACKED Cancel {
  MessageHeader header;
  Be64 order_ref;
  Be32 canceled_shares;
};

struct MDF_PACKED Delete {
  MessageHeader header;
  Be64 order_ref;
};

struct MDF_PACKED Replace {
  MessageHeader header;
  Be64 old_order_ref;
  Be64 new_order_ref;
  Be32 shares;
  Be32 price;
};

struct MDF_PACKED Trade {
  MessageHeader header;
  Be64 order_ref;
  char side;
  Be32 shares;
  char stock[8];
  Be32 price;
  Be64 match_number;
};

#if !defined(__GNUC__) && !defined(__clang__)
#pragma pack(pop)
#endif

#undef MDF_PACKED

static_assert(sizeof(MessageHeader) == 11);
static_assert(sizeof(AddOrder) == 36);
static_assert(sizeof(Execute) == 31);
static_assert(sizeof(Cancel) == 23);
static_assert(sizeof(Delete) == 19);
static_assert(sizeof(Replace) == 35);
static_assert(sizeof(Trade) == 44);

static_assert(std::is_trivially_copyable_v<AddOrder>);
static_assert(std::is_trivially_copyable_v<Execute>);
static_assert(std::is_trivially_copyable_v<Cancel>);
static_assert(std::is_trivially_copyable_v<Delete>);
static_assert(std::is_trivially_copyable_v<Replace>);
static_assert(std::is_trivially_copyable_v<Trade>);

[[nodiscard]] inline std::uint16_t payload_size(char type) noexcept {
  switch (type) {
    case static_cast<char>(MessageType::AddOrder):
      return sizeof(AddOrder);
    case static_cast<char>(MessageType::Execute):
      return sizeof(Execute);
    case static_cast<char>(MessageType::Cancel):
      return sizeof(Cancel);
    case static_cast<char>(MessageType::Delete):
      return sizeof(Delete);
    case static_cast<char>(MessageType::Replace):
      return sizeof(Replace);
    case static_cast<char>(MessageType::Trade):
      return sizeof(Trade);
    default:
      return 0;
  }
}

struct MessageCounts {
  std::uint64_t add = 0;
  std::uint64_t execute = 0;
  std::uint64_t cancel = 0;
  std::uint64_t del = 0;
  std::uint64_t replace = 0;
  std::uint64_t trade = 0;

  [[nodiscard]] std::uint64_t total() const noexcept {
    return add + execute + cancel + del + replace + trade;
  }

  void bump(char type) noexcept {
    switch (type) {
      case static_cast<char>(MessageType::AddOrder):
        ++add;
        break;
      case static_cast<char>(MessageType::Execute):
        ++execute;
        break;
      case static_cast<char>(MessageType::Cancel):
        ++cancel;
        break;
      case static_cast<char>(MessageType::Delete):
        ++del;
        break;
      case static_cast<char>(MessageType::Replace):
        ++replace;
        break;
      case static_cast<char>(MessageType::Trade):
        ++trade;
        break;
      default:
        break;
    }
  }
};

enum class ParseError {
  None,
  TruncatedLength,
  TruncatedPayload,
  UnknownType,
  BadLength,
};

struct ParseResult {
  ParseError error = ParseError::None;
  std::size_t offset = 0;
  std::uint64_t messages = 0;
};

template <typename T>
[[nodiscard]] inline const T& message_at(const std::byte* p) noexcept {
  return *reinterpret_cast<const T*>(p);
}

template <typename Handler>
[[nodiscard]] inline ParseResult parse_buffer(std::span<const std::byte> bytes,
                                              Handler&& handler) noexcept {
  std::size_t offset = 0;
  std::uint64_t messages = 0;

  while (offset < bytes.size()) {
    if (bytes.size() - offset < 2) {
      return {ParseError::TruncatedLength, offset, messages};
    }

    const auto payload_len = load_len(bytes.data() + offset);
    const std::size_t payload_offset = offset + 2;
    const std::size_t next_offset = payload_offset + payload_len;
    if (next_offset > bytes.size()) {
      return {ParseError::TruncatedPayload, offset, messages};
    }

    const auto* payload = bytes.data() + payload_offset;
    if (payload_len == 0) {
      return {ParseError::BadLength, offset, messages};
    }
    const char type = static_cast<char>(payload[0]);
    const std::uint16_t expected = payload_size(type);
    if (expected == 0) {
      return {ParseError::UnknownType, offset, messages};
    }
    if (payload_len != expected) {
      return {ParseError::BadLength, offset, messages};
    }

    // A single predictable switch is the parser's dispatch point.  The handler
    // receives a typed view into the mmap buffer; no message object is copied.
    switch (type) {
      case static_cast<char>(MessageType::AddOrder):
        handler(message_at<AddOrder>(payload));
        break;
      case static_cast<char>(MessageType::Execute):
        handler(message_at<Execute>(payload));
        break;
      case static_cast<char>(MessageType::Cancel):
        handler(message_at<Cancel>(payload));
        break;
      case static_cast<char>(MessageType::Delete):
        handler(message_at<Delete>(payload));
        break;
      case static_cast<char>(MessageType::Replace):
        handler(message_at<Replace>(payload));
        break;
      case static_cast<char>(MessageType::Trade):
        handler(message_at<Trade>(payload));
        break;
      default:
        return {ParseError::UnknownType, offset, messages};
    }

    ++messages;
    offset = next_offset;
  }

  return {ParseError::None, offset, messages};
}

}  // namespace mdf::itch
