#pragma once

// Reading the lists of numbers that OFD writes as attribute or element text: "0 0 210 297",
// "1.5 2.5", a colour's "156 82 35". One parser for the whole layer, so a document cannot be
// read with one set of rules for a page box and another for a matrix.

#include <charconv>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace ofd {
namespace numbers {

constexpr bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

}  // namespace numbers

// One number read in full: false when the text is empty or carries trailing characters, which is how
// "0.5mm" is rejected instead of read as 0.5. std::from_chars also accepts the "inf" and "nan"
// spellings, which are not numbers this layer can use -- a NaN coordinate would survive any later
// clamp -- so non-finite values are rejected here.
inline bool parse_real(std::string_view text, float& out) {
  const char* const first = text.data();
  const char* const last = first + text.size();
  if (first == last) {
    return false;
  }
  const std::from_chars_result result = std::from_chars(first, last, out);
  return result.ec == std::errc{} && result.ptr == last && std::isfinite(out);
}

// One integer read in full, with the same rule as parse_real().
inline bool parse_int(std::string_view text, int& out) {
  const char* const first = text.data();
  const char* const last = first + text.size();
  if (first == last) {
    return false;
  }
  const std::from_chars_result result = std::from_chars(first, last, out);
  return result.ec == std::errc{} && result.ptr == last;
}

// The other direction: a list of numbers as the one-line, space-separated text an OFD attribute
// holds. Used where the model keeps numbers and a consumer still reads the text -- the dash
// pattern the layout pass parses.
inline std::string format_real_list(const std::vector<float>& values) {
  std::string out;
  char buffer[32];
  for (const float value : values) {
    const std::to_chars_result result = std::to_chars(buffer, buffer + sizeof buffer, value);
    if (result.ec != std::errc{}) {
      continue;
    }
    if (!out.empty()) {
      out.push_back(' ');
    }
    out.append(buffer, static_cast<std::size_t>(result.ptr - buffer));
  }
  return out;
}

}  // namespace ofd
