#include "ofd/color.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "ofd/content.hpp"

namespace ofd {
namespace {

// Clamps to [0,1]. Written as max-then-min so a NaN, which parses are supposed to reject,
// still lands on 0 rather than propagating into the byte conversion.
float clamp01(float value) { return std::min(1.0f, std::max(0.0f, value)); }

// One 0-255 channel, rounded so 0.5 needs no tie-breaking guess from the reader.
std::uint32_t channel(float value) {
  return static_cast<std::uint32_t>(std::lround(clamp01(value) * 255.0f));
}

}  // namespace

std::uint32_t to_bgra(const Color& c) {
  float red = 0;
  float green = 0;
  float blue = 0;
  switch (c.kind) {
    case Color::Kind::Gray:
      red = green = blue = c.c[0];
      break;
    case Color::Kind::Cmyk: {
      const float black = clamp01(c.c[3]);
      red = 1.0f - std::min(1.0f, clamp01(c.c[0]) + black);
      green = 1.0f - std::min(1.0f, clamp01(c.c[1]) + black);
      blue = 1.0f - std::min(1.0f, clamp01(c.c[2]) + black);
      break;
    }
    case Color::Kind::Rgb:
    default:
      red = c.c[0];
      green = c.c[1];
      blue = c.c[2];
      break;
  }
  return (channel(c.alpha) << 24) | (channel(red) << 16) | (channel(green) << 8) |
         channel(blue);
}

}  // namespace ofd
