#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace mdf {

[[nodiscard]] inline std::uint64_t mix_u64(std::uint64_t x) noexcept {
  x ^= x >> 33U;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33U;
  x *= 0xc4ceb9fe1a85ec53ULL;
  x ^= x >> 33U;
  return x;
}

template <typename K>
[[nodiscard]] inline std::uint64_t hash_key(const K& key) noexcept {
  if constexpr (std::is_enum_v<K>) {
    return mix_u64(static_cast<std::uint64_t>(key));
  } else if constexpr (std::is_integral_v<K>) {
    return mix_u64(static_cast<std::uint64_t>(key));
  } else {
    static_assert(std::is_integral_v<K>, "flat hash only supports integral keys");
  }
}

[[nodiscard]] inline std::size_t next_power_of_two(std::size_t value) noexcept {
  if (value <= 2) {
    return 2;
  }
  return std::bit_ceil(value);
}

template <typename K, typename V>
class FlatHashMap {
 public:
  struct Entry {
    K key {};
    V value {};
    bool occupied = false;
  };

  FlatHashMap() { reserve(16); }
  explicit FlatHashMap(std::size_t expected_entries) { reserve(expected_entries); }

  void reserve(std::size_t expected_entries) {
    const std::size_t slots =
        next_power_of_two(static_cast<std::size_t>(expected_entries * 1.5) + 8);
    slots_.assign(slots, Entry {});
    mask_ = slots - 1;
    size_ = 0;
  }

  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] std::size_t capacity() const noexcept { return slots_.size(); }

  [[nodiscard]] V* find(const K& key) noexcept {
    Entry* entry = find_entry(key);
    return entry == nullptr ? nullptr : &entry->value;
  }

  [[nodiscard]] const V* find(const K& key) const noexcept {
    const Entry* entry = find_entry(key);
    return entry == nullptr ? nullptr : &entry->value;
  }

  template <typename MakeValue>
  V& get_or_insert(const K& key, MakeValue&& make_value) {
    ensure_load();
    Entry* insert_slot = nullptr;
    Entry* existing = find_slot(key, &insert_slot);
    if (existing != nullptr) {
      return existing->value;
    }
    insert_slot->key = key;
    insert_slot->value = make_value();
    insert_slot->occupied = true;
    ++size_;
    return insert_slot->value;
  }

  V& insert_or_assign(const K& key, const V& value) {
    ensure_load();
    Entry* insert_slot = nullptr;
    Entry* existing = find_slot(key, &insert_slot);
    if (existing != nullptr) {
      existing->value = value;
      return existing->value;
    }
    insert_slot->key = key;
    insert_slot->value = value;
    insert_slot->occupied = true;
    ++size_;
    return insert_slot->value;
  }

  [[nodiscard]] const std::vector<Entry>& entries() const noexcept { return slots_; }

 private:
  [[nodiscard]] Entry* find_entry(const K& key) noexcept {
    Entry* insert_slot = nullptr;
    return find_slot(key, &insert_slot);
  }

  [[nodiscard]] const Entry* find_entry(const K& key) const noexcept {
    if (slots_.empty()) {
      return nullptr;
    }
    std::size_t idx = hash_key(key) & mask_;
    for (;;) {
      const Entry& entry = slots_[idx];
      if (!entry.occupied) {
        return nullptr;
      }
      if (entry.key == key) {
        return &entry;
      }
      idx = (idx + 1) & mask_;
    }
  }

  [[nodiscard]] Entry* find_slot(const K& key, Entry** insert_slot) noexcept {
    std::size_t idx = hash_key(key) & mask_;
    for (;;) {
      Entry& entry = slots_[idx];
      if (!entry.occupied) {
        *insert_slot = &entry;
        return nullptr;
      }
      if (entry.key == key) {
        return &entry;
      }
      idx = (idx + 1) & mask_;
    }
  }

  void ensure_load() {
    if ((size_ + 1) * 10 < slots_.size() * 7) {
      return;
    }
    rehash(slots_.size() * 2);
  }

  void rehash(std::size_t slots) {
    std::vector<Entry> old;
    old.swap(slots_);
    slots_.assign(next_power_of_two(slots), Entry {});
    mask_ = slots_.size() - 1;
    size_ = 0;
    for (const Entry& entry : old) {
      if (entry.occupied) {
        insert_or_assign(entry.key, entry.value);
      }
    }
  }

  std::vector<Entry> slots_;
  std::size_t mask_ = 0;
  std::size_t size_ = 0;
};

}  // namespace mdf
