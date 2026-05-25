#include "hss_sampler.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace md {

bool HssReader::read_channels(float* out, std::size_t n) {
  if (n == 0 || out == nullptr) {
    return false;
  }

  std::vector<ScopeChannelDef> active;
  active.reserve(channels_.size());
  for (const auto& ch : channels_) {
    if (ch.enabled) {
      active.push_back(ch);
    }
  }
  if (active.empty()) {
    return false;
  }
  const std::size_t n_active = std::min(active.size(), n);

  std::uint8_t buf[8]{};
  std::string err;
  for (std::size_t i = 0; i < n_active; ++i) {
    const auto& ch = active[i];
    const int nbytes = static_cast<int>(ch.size);
    if (!jlink_.read_mem_bytes(ch.address, buf, nbytes, err)) {
      last_err_ = ch.name + " @0x" + [&]() {
        char a[16];
        snprintf(a, sizeof(a), "%08X", ch.address);
        return std::string(a);
      }() + ": " + err;
      return false;
    }
    out[i] = decode_scope_sample(buf, ch.size, ch.type);
    if (!std::isfinite(out[i])) {
      return false;
    }
  }
  return true;
}

bool HssReader::poll() {
  const std::size_t n_enabled = [&]() {
    std::size_t c = 0;
    for (const auto& ch : channels_) {
      if (ch.enabled) {
        ++c;
      }
    }
    return std::min(c, kMaxScopeChannels);
  }();
  if (n_enabled == 0) {
    return false;
  }

  float vals[kMaxScopeChannels]{};
  if (read_channels(vals, n_enabled)) {
    ring_.set_channel_count(n_enabled);
    ring_.push(vals, n_enabled);
    last_val_count_ = n_enabled;
    for (std::size_t i = 0; i < n_enabled; ++i) {
      last_vals_[i] = vals[i];
    }
    last_err_.clear();
    if (last_val_count_ > 0) {
      bool same = stale_count_ > 0;
      for (std::size_t i = 0; i < last_val_count_; ++i) {
        if (vals[i] != stale_ref_[i]) {
          same = false;
          break;
        }
      }
      if (same) {
        ++stale_count_;
      } else {
        stale_count_ = 0;
        for (std::size_t i = 0; i < last_val_count_; ++i) {
          stale_ref_[i] = vals[i];
        }
      }
      if (stale_count_ >= 80) {
        stale_warned_ = true;
      }
    }
    ++frames_ok_;
    return true;
  }
  ++frames_drop_;
  return false;
}

void HssReader::reset_stale_tracking() {
  stale_count_ = 0;
  stale_warned_ = false;
  last_val_count_ = 0;
}

}  // namespace md
