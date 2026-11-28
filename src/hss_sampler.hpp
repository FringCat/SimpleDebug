#pragma once

// HSS 采样器：由监视线程独占调用 poll()，UI 线程只读统计值。
// 旧实现把 channels_ / last_err_ / last_vals_ 当无锁共享，UI 勾选通道时会与采样线程
// 的遍历撞车（vector 重新分配 → 迭代器失效 → UAF）。现在通道配置走"请求—应用"
// 两段式：UI 线程只投递配置，采样线程在 poll() 开头原子换入。

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "jlink_drv.hpp"
#include "scope_channel.hpp"
#include "scope_ring.hpp"

namespace md {

class HssReader {
 public:
  HssReader(JLinkDrv& jlink, ScopeRing& ring) : jlink_(jlink), ring_(ring) {}

  // 线程安全：可从任意线程调用，下一次 poll() 生效。
  void request_channels(const std::vector<ScopeChannelDef>& channels);
  // 兼容旧调用名。
  void set_channels(const std::vector<ScopeChannelDef>& channels) {
    request_channels(channels);
  }

  void reset_stale_tracking();

  // 只能由持有 JLinkDrv 的线程（监视线程）调用。
  bool poll();

  std::uint64_t frames_ok() const;
  std::uint64_t frames_drop() const;
  std::string last_error() const;
  std::vector<float> last_values() const;
  std::size_t last_value_count() const;
  bool values_look_stale() const;
  // 当前已应用的通道数（UI 用它决定绘图上限）。
  std::size_t channel_count() const;

 private:
  bool read_channels(float* out, std::size_t n, std::size_t& ok_count);
  void apply_pending_locked();

  JLinkDrv& jlink_;
  ScopeRing& ring_;
  mutable std::mutex mu_;

  std::vector<ScopeChannelDef> channels_;  // 采样线程独占读
  std::vector<ScopeChannelDef> pending_;   // 待应用配置
  bool has_pending_ = false;

  std::uint64_t frames_ok_ = 0;
  std::uint64_t frames_drop_ = 0;
  std::string last_err_;
  float last_vals_[kMaxScopeChannels]{};
  std::size_t last_val_count_ = 0;
  float stale_ref_[kMaxScopeChannels]{};
  std::size_t stale_count_ = 0;
  bool stale_warned_ = false;
};

}  // namespace md
