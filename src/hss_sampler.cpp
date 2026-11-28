#include "hss_sampler.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace md {
namespace {

std::string addr_text(std::uint32_t addr) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "0x%08X", addr);
  return buf;
}

}  // namespace

void HssReader::request_channels(const std::vector<ScopeChannelDef>& channels) {
  std::lock_guard<std::mutex> lock(mu_);
  pending_ = channels;
  has_pending_ = true;
}

void HssReader::apply_pending_locked() {
  if (!has_pending_) return;
  channels_ = pending_;
  pending_.clear();
  has_pending_ = false;
  stale_count_ = 0;
  stale_warned_ = false;
  last_val_count_ = 0;
  last_err_.clear();
}

bool HssReader::read_channels(float* out, std::size_t n, std::size_t& ok_count) {
  ok_count = 0;
  if (n == 0 || out == nullptr) return false;

  const ScopeChannelDef* active[kMaxScopeChannels] = {};
  std::size_t n_active = 0;
  for (const ScopeChannelDef& ch : channels_) {
    if (!ch.enabled) continue;
    if (n_active >= kMaxScopeChannels) break;
    active[n_active++] = &ch;
  }
  if (n_active == 0) return false;

  const std::size_t count = std::min(n_active, n);
  std::uint8_t buf[8] = {};
  std::string first_err;
  std::string err;

  // 单个通道读失败不再让整帧作废：保留上一帧该通道的值继续跑。
  // 否则固件里一个被优化掉的符号就能让整个示波器永久停摆。
  for (std::size_t i = 0; i < count; ++i) {
    const ScopeChannelDef& ch = *active[i];
    if (ch.size == 0 || ch.size > sizeof(buf)) {
      if (first_err.empty()) first_err = ch.name + " has an unsupported sample size";
      continue;
    }
    if (!jlink_.read_mem_bytes(ch.address, buf, static_cast<int>(ch.size), err)) {
      if (first_err.empty()) first_err = ch.name + " @" + addr_text(ch.address) + ": " + err;
      continue;
    }
    const float value = decode_scope_sample(buf, ch.size, ch.type);
    if (!std::isfinite(value)) {
      if (first_err.empty()) first_err = ch.name + " decoded to a non-finite value";
      continue;
    }
    out[i] = value;
    ++ok_count;
  }

  if (ok_count > 0) {
    if (!first_err.empty()) {
      std::lock_guard<std::mutex> lock(mu_);
      last_err_ = first_err + " (其他通道仍在采样)";
    }
    return true;
  }
  std::lock_guard<std::mutex> lock(mu_);
  last_err_ = first_err.empty() ? "no channel could be read" : first_err;
  return false;
}

bool HssReader::poll() {
  std::size_t n_enabled = 0;
  {
    std::lock_guard<std::mutex> lock(mu_);
    apply_pending_locked();
    for (const ScopeChannelDef& ch : channels_) {
      if (ch.enabled) ++n_enabled;
    }
    n_enabled = std::min(n_enabled, static_cast<std::size_t>(kMaxScopeChannels));
  }
  if (n_enabled == 0) return false;

  float vals[kMaxScopeChannels] = {};
  // 先取上一帧，保证失败通道沿用旧值而不是掉成 0。
  {
    std::lock_guard<std::mutex> lock(mu_);
    std::memcpy(vals, last_vals_, sizeof(vals));
  }

  std::size_t ok_count = 0;
  if (!read_channels(vals, n_enabled, ok_count)) {
    std::lock_guard<std::mutex> lock(mu_);
    ++frames_drop_;
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(mu_);
    ring_.set_channel_count(n_enabled);
    ring_.push(vals, n_enabled);
    last_val_count_ = n_enabled;
    std::memcpy(last_vals_, vals, sizeof(float) * n_enabled);

    bool same = last_val_count_ > 0;
    for (std::size_t i = 0; i < n_enabled; ++i) {
      if (vals[i] != stale_ref_[i]) {
        same = false;
        break;
      }
    }
    if (same) {
      ++stale_count_;
    } else {
      stale_count_ = 0;
      std::memcpy(stale_ref_, vals, sizeof(float) * n_enabled);
    }
    if (stale_count_ >= 80) stale_warned_ = true;
    ++frames_ok_;
    if (ok_count == n_enabled) last_err_.clear();
  }
  return true;
}

void HssReader::reset_stale_tracking() {
  std::lock_guard<std::mutex> lock(mu_);
  stale_count_ = 0;
  stale_warned_ = false;
  last_val_count_ = 0;
}

std::uint64_t HssReader::frames_ok() const {
  std::lock_guard<std::mutex> lock(mu_);
  return frames_ok_;
}

std::uint64_t HssReader::frames_drop() const {
  std::lock_guard<std::mutex> lock(mu_);
  return frames_drop_;
}

std::string HssReader::last_error() const {
  std::lock_guard<std::mutex> lock(mu_);
  return last_err_;
}

std::vector<float> HssReader::last_values() const {
  std::lock_guard<std::mutex> lock(mu_);
  return std::vector<float>(last_vals_, last_vals_ + last_val_count_);
}

std::size_t HssReader::last_value_count() const {
  std::lock_guard<std::mutex> lock(mu_);
  return last_val_count_;
}

bool HssReader::values_look_stale() const {
  std::lock_guard<std::mutex> lock(mu_);
  return stale_warned_;
}

std::size_t HssReader::channel_count() const {
  std::lock_guard<std::mutex> lock(mu_);
  return channels_.size();
}

}  // namespace md
