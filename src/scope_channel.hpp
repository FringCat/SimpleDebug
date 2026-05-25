#pragma once

#include <cstdint>
#include <string>

namespace md {

enum class ScopeValueType { Float32, Int32, Uint32, Int16, Uint16, Int8, Uint8 };

inline constexpr std::size_t kMaxScopeChannels = 24;

struct ScopeChannelDef {
  std::string name;
  std::uint32_t address = 0;
  std::uint8_t size = 4;
  ScopeValueType type = ScopeValueType::Float32;
  bool enabled = true;
};

float decode_scope_sample(const std::uint8_t* bytes, std::uint8_t size,
                          ScopeValueType type);

}  // namespace md
