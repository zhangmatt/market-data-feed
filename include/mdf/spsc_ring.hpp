#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace mdf {

template <typename T>
class SpscRing {
 public:
  explicit SpscRing(std::size_t capacity)
      : capacity_(round_pow2(capacity)), mask_(capacity_ - 1), slots_(capacity_) {}

  SpscRing(const SpscRing&) = delete;
  SpscRing& operator=(const SpscRing&) = delete;

  [[nodiscard]] bool try_push(const T& value) noexcept {
    const std::uint64_t head = head_.value.load(std::memory_order_relaxed);
    const std::uint64_t next = head + 1;
    if (next - tail_.value.load(std::memory_order_acquire) > capacity_) {
      return false;
    }
    slots_[head & mask_] = value;
    head_.value.store(next, std::memory_order_release);
    return true;
  }

  void push_spin(const T& value) noexcept {
    while (!try_push(value)) {
      std::this_thread::yield();
    }
  }

  [[nodiscard]] bool try_pop(T& value) noexcept {
    const std::uint64_t tail = tail_.value.load(std::memory_order_relaxed);
    if (head_.value.load(std::memory_order_acquire) == tail) {
      return false;
    }
    value = slots_[tail & mask_];
    tail_.value.store(tail + 1, std::memory_order_release);
    return true;
  }

  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

 private:
  struct alignas(64) Cursor {
    std::atomic<std::uint64_t> value {0};
  };

  [[nodiscard]] static std::size_t round_pow2(std::size_t value) noexcept {
    std::size_t out = 1;
    while (out < value) {
      out <<= 1U;
    }
    return out < 2 ? 2 : out;
  }

  const std::size_t capacity_;
  const std::size_t mask_;
  std::vector<T> slots_;
  Cursor head_;
  Cursor tail_;
};

}  // namespace mdf
