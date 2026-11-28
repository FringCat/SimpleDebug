#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <vector>

#include "scope_channel.hpp"

namespace md {

inline constexpr std::size_t kScopeCapacity = 16384;

/** Lock-free-ish SPSC ring: sampler thread pushes, UI thread snapshots. */
class ScopeRing {
public:
  void set_channel_count(std::size_t n);
  std::size_t channel_count() const {
    return channel_count_.load(std::memory_order_acquire);
  }

  void push(const float* values, std::size_t n);

  /** `out[ch]` receives up to `max_points` samples per channel. */
  void snapshot(std::vector<std::vector<float>>& out, std::size_t max_points) const;

  std::size_t count() const { return count_.load(std::memory_order_acquire); }

private:
  std::atomic<std::size_t> channel_count_{0};
  std::array<std::array<float, kScopeCapacity>, kMaxScopeChannels> data_{};
  std::atomic<std::size_t> head_{0};
  std::atomic<std::size_t> count_{0};
};

}  // namespace md
