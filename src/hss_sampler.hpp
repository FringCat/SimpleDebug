#pragma once

#include <cstdint>
#include <vector>

#include "jlink_drv.hpp"
#include "scope_channel.hpp"
#include "scope_ring.hpp"

namespace md {

/** HSS reader — must run only on the thread that owns JLinkDrv. */
class HssReader {
public:
  HssReader(JLinkDrv& jlink, ScopeRing& ring) : jlink_(jlink), ring_(ring) {}

  void set_channels(const std::vector<ScopeChannelDef>& channels) {
    channels_ = channels;
    reset_stale_tracking();
  }

  void reset_stale_tracking();

  bool poll();
  std::uint64_t frames_ok() const { return frames_ok_; }
  std::uint64_t frames_drop() const { return frames_drop_; }
  const std::string& last_error() const { return last_err_; }
  const float* last_values() const { return last_vals_; }
  std::size_t last_value_count() const { return last_val_count_; }
  bool values_look_stale() const { return stale_warned_; }

private:
  bool read_channels(float* out, std::size_t n);

  JLinkDrv& jlink_;
  ScopeRing& ring_;
  std::vector<ScopeChannelDef> channels_;
  std::uint32_t last_seq_ = 0;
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
