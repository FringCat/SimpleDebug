#include "scope_ring.hpp"

#include <algorithm>

namespace md {

void ScopeRing::set_channel_count(std::size_t n) {
  channel_count_.store(std::min(n, kMaxScopeChannels), std::memory_order_release);
}

void ScopeRing::push(const float* values, std::size_t n) {
  const std::size_t ch_n =
      std::min(n, channel_count_.load(std::memory_order_acquire));
  if (ch_n == 0 || values == nullptr) {
    return;
  }
  const std::size_t idx = head_.load(std::memory_order_relaxed);
  for (std::size_t c = 0; c < ch_n; ++c) {
    data_[c][idx] = values[c];
  }
  head_.store((idx + 1) % kScopeCapacity, std::memory_order_release);

  std::size_t cnt = count_.load(std::memory_order_relaxed);
  if (cnt < kScopeCapacity) {
    count_.store(cnt + 1, std::memory_order_release);
  }
}

void ScopeRing::snapshot(std::vector<std::vector<float>>& out,
                         std::size_t max_points) const {
  // count_ 只读一次：旧实现里两次独立 load 会得到不一致的窗口，导致画面抖动。
  const std::size_t cap = std::min(count_.load(std::memory_order_acquire), kScopeCapacity);
  const std::size_t ch_n =
      std::min(channel_count_.load(std::memory_order_acquire), kMaxScopeChannels);
  out.resize(ch_n);
  const std::size_t n = std::min(cap, max_points);
  const std::size_t head = head_.load(std::memory_order_acquire);
  const std::size_t start = (head + kScopeCapacity - n) % kScopeCapacity;

  for (std::size_t c = 0; c < ch_n; ++c) {
    out[c].resize(n);
    for (std::size_t i = 0; i < n; ++i) {
      const std::size_t pos = (start + i) % kScopeCapacity;
      out[c][i] = data_[c][pos];
    }
  }
}

}  // namespace md
