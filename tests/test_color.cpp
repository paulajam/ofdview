#include <cstdint>

#include "ofd/color.hpp"
#include "ofd/content.hpp"
#include "ofd/paint.hpp"
#include "ofd/schema/page.hpp"
#include "test_framework.hpp"

namespace {

ofd::Color rgb(float r, float g, float b) {
  ofd::Color color;
  color.kind = ofd::Color::Kind::Rgb;
  color.c[0] = r;
  color.c[1] = g;
  color.c[2] = b;
  return color;
}

ofd::Color cmyk(float c, float m, float y, float k) {
  ofd::Color color;
  color.kind = ofd::Color::Kind::Cmyk;
  color.c[0] = c;
  color.c[1] = m;
  color.c[2] = y;
  color.c[3] = k;
  return color;
}

ofd::Color gray(float v) {
  ofd::Color color;
  color.kind = ofd::Color::Kind::Gray;
  color.c[0] = v;
  return color;
}

// One 0-255 channel of a packed colour: 24 is alpha, 16 red, 8 green, 0 blue.
std::uint32_t channel(std::uint32_t packed, unsigned shift) {
  return (packed >> shift) & 0xFFu;
}

}  // namespace

TEST(color_rgb_to_bgra) {
  // Opaque red: alpha and red at full, green and blue empty.
  CHECK_EQ(ofd::to_bgra(rgb(1.0f, 0.0f, 0.0f)), 0xFFFF0000u);
}

TEST(color_cmyk_to_bgra) {
  // No cyan, full magenta and yellow: red.
  CHECK_EQ(ofd::to_bgra(cmyk(0.0f, 1.0f, 1.0f, 0.0f)), 0xFFFF0000u);
}

TEST(color_gray_to_bgra) {
  // 0.5 grey rounds to 0x80 on every channel; one step either way is still correct.
  const std::uint32_t packed = ofd::to_bgra(gray(0.5f));
  for (const unsigned shift : {16u, 8u, 0u}) {
    CHECK(channel(packed, shift) >= 0x7Fu && channel(packed, shift) <= 0x81u);
  }
  CHECK_EQ(channel(packed, 24), 0xFFu);
}

TEST(color_alpha_applied) {
  ofd::Color color = rgb(0.0f, 0.0f, 0.0f);
  color.alpha = 0.5f;
  // Half-transparent black.
  CHECK_EQ(ofd::to_bgra(color), 0x80000000u);
  CHECK_EQ(channel(ofd::to_bgra(color), 24), 128u);
}

TEST(color_clamps_out_of_range) {
  // A negative component would wrap an 8-bit channel; a huge one would overflow it.
  const std::uint32_t packed = ofd::to_bgra(rgb(-1e9f, 5.0f, 0.0f));
  CHECK_EQ(channel(packed, 16), 0u);
  CHECK_EQ(channel(packed, 8), 255u);
  CHECK_EQ(channel(packed, 0), 0u);
  CHECK_EQ(channel(packed, 24), 255u);
}

TEST(color_gradient_without_extend_pads) {
  // `Extend` absent is not a written 0. Page.xsd defaults it to 0 (draw nothing beyond the ramp),
  // while the reader these pages are compared against pads -- which is what a gradient with no
  // `Extend` looks like in every document here. The ruling is in the design doc and the README;
  // this pins it so a future edit to the default is a failing test, not a silent pixel change.
  ofd::schema::CT_AxialShd axial;
  axial.start_point = ofd::Pos{0.0f, 0.0f};
  axial.end_point = ofd::Pos{10.0f, 0.0f};
  ofd::schema::GradientStop first;
  first.position = 0.0f;
  first.color.value = std::vector<float>{255.0f, 0.0f, 0.0f};
  ofd::schema::GradientStop last;
  last.position = 1.0f;
  last.color.value = std::vector<float>{0.0f, 0.0f, 255.0f};
  axial.stops = {first, last};

  ofd::schema::CT_Color color;
  color.axial = axial;
  const std::optional<ofd::Paint> paint = ofd::paint_from_color(color, nullptr);
  REQUIRE(paint.has_value());
  REQUIRE(paint->gradient.has_value());
  CHECK_EQ(paint->gradient->extend, 1);
}
