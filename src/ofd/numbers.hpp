#pragma once

// Reading the lists of numbers that OFD writes as attribute or element text: "0 0 210 297",
// "1.5 2.5", a colour's "156 82 35". One parser for the whole layer, so a document cannot be
// read with one set of rules for a page box and another for a matrix.

#include <charconv>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <string>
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
