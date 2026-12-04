#pragma once

// Reading the lists of numbers that OFD writes as attribute or element text: "0 0 210 297",
// "1.5 2.5", a colour's "156 82 35". One parser for the whole layer, so a document cannot be
// read with one set of rules for a page box and another for a matrix.

#include <charconv>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <system_error>
#include <vector>

namespace ofd {
namespace numbers {

constexpr bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

}  // namespace numbers

// Whitespace-separated reals, each token read in full and required to be finite: "1 2.5 -3"
// yields three values, "0.5mm" or "1e999" yields none and clears `out`. An all-or-nothing
// answer keeps a caller from acting on half a box or half a matrix.
inline bool parse_real_list(std::string_view text, std::vector<float>& out) {
  out.clear();
  std::size_t index = 0;
  while (index < text.size()) {
    while (index < text.size() && numbers::is_space(text[index])) {
      ++index;
    }
    if (index >= text.size()) {
      break;
    }
    std::size_t end = index;
    while (end < text.size() && !numbers::is_space(text[end])) {
      ++end;
    }
    float value = 0.0f;
    const std::from_chars_result result =
        std::from_chars(text.data() + index, text.data() + end, value);
    if (result.ec != std::errc{} || result.ptr != text.data() + end ||
        !std::isfinite(value)) {
      out.clear();
      return false;
    }
    out.push_back(value);
    index = end;
  }
  return true;
}

}  // namespace ofd
