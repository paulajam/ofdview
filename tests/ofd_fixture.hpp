#pragma once

// Shared test fixtures: byte-view helpers used by the binary-format tests.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace ofd::test {

inline std::span<const std::byte> as_bytes(std::string_view s) {
  return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
}

template <std::size_t N>
std::span<const std::byte> as_bytes(const std::uint8_t (&a)[N]) {
  return {reinterpret_cast<const std::byte*>(a), N};
}

}  // namespace ofd::test
