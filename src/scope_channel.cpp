#include "scope_channel.hpp"

#include <cmath>
#include <cstring>

namespace md {

float decode_scope_sample(const std::uint8_t* bytes, std::uint8_t size,
                          ScopeValueType type) {
  if (size < 1 || bytes == nullptr) {
    return NAN;
  }
  switch (type) {
    case ScopeValueType::Float32: {
      if (size < 4) {
        return NAN;
      }
      float v = 0.0f;
      std::memcpy(&v, bytes, 4);
      return std::isfinite(v) ? v : NAN;
    }
    case ScopeValueType::Int32: {
      if (size < 4) {
        return NAN;
      }
      std::int32_t v = 0;
      std::memcpy(&v, bytes, 4);
      return static_cast<float>(v);
    }
    case ScopeValueType::Uint32: {
      if (size < 4) {
        return NAN;
      }
      std::uint32_t v = 0;
      std::memcpy(&v, bytes, 4);
      return static_cast<float>(v);
    }
    case ScopeValueType::Int16: {
      if (size < 2) {
        return NAN;
      }
      std::int16_t v = 0;
      std::memcpy(&v, bytes, 2);
      return static_cast<float>(v);
    }
    case ScopeValueType::Uint16: {
      if (size < 2) {
        return NAN;
      }
      std::uint16_t v = 0;
      std::memcpy(&v, bytes, 2);
      return static_cast<float>(v);
    }
    case ScopeValueType::Int8: {
      std::int8_t v = static_cast<std::int8_t>(bytes[0]);
      return static_cast<float>(v);
    }
    case ScopeValueType::Uint8:
      return static_cast<float>(bytes[0]);
  }
  return NAN;
}

}  // namespace md
