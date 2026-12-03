// Pixel tests for the text half of the Direct2D renderer. Every test draws a hand-built
// display list into an offscreen bitmap and reads the ink back, so the assertions describe
// what a reader of the page sees: there is ink, the advances move the glyphs, the size
// changes the height. Glyph shapes are never compared, because a font update must not break
// the build.

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "ofd/display_list.hpp"
#include "pixel.hpp"
#include "render/d2d_device.hpp"
#include "render/font_provider.hpp"
#include "test_framework.hpp"

namespace {

using ofd::DisplayList;
using ofd::GlyphRunItem;
using ofd::test::Bitmap;
using ofd::test::count_pixels_near;
using ofd::test::render_display_list;

// 0xAARRGGBB, opaque black.
constexpr std::uint32_t kBlack = 0xFF000000;

// A pixel is ink when it is clearly darker than the white canvas: antialiased edges are
// neither, and their exact coverage is not what these tests are about.
constexpr int kInkThreshold = 128;

// One provider for the whole run: it owns a DirectWrite factory, a registered font file
// loader and the system font collection, all of which cost more than a test does.
ofd::render::FontProvider& fonts() {
  static ofd::render::D2dDevice device = ofd::render::D2dDevice::create();
  static ofd::render::FontProvider provider(device);
  return provider;
}

DisplayList canvas(float width_dip = 200.0f, float height_dip = 100.0f) {
  DisplayList list;
  list.width_dip = width_dip;
  list.height_dip = height_dip;
  return list;
}

GlyphRunItem text_run(std::string utf8, float size_dip, float origin_x, float origin_y) {
  GlyphRunItem run;
  run.font_family = "Segoe UI";
  run.size_dip = size_dip;
  run.utf8 = std::move(utf8);
  run.origin_x = origin_x;
  run.origin_y = origin_y;
  run.color_bgra = kBlack;
  return run;
}

int count_ink(const Bitmap& bitmap) {
  int count = 0;
  for (int y = 0; y < bitmap.h; ++y) {
    for (int x = 0; x < bitmap.w; ++x) {
      const std::uint8_t* pixel = bitmap.at(x, y);
      if (pixel != nullptr && pixel[2] < kInkThreshold && pixel[1] < kInkThreshold &&
          pixel[0] < kInkThreshold) {
        ++count;
      }
    }
  }
  return count;
}

// Bounding box of the ink on the canvas; `empty` when nothing was drawn.
struct Bounds {
  int left{0};
  int top{0};
  int right{-1};
  int bottom{-1};
  bool empty() const { return right < left || bottom < top; }
  int width() const { return right - left + 1; }
  int height() const { return bottom - top + 1; }
};

Bounds ink_bounds(const Bitmap& bitmap) {
  Bounds box;
  for (int y = 0; y < bitmap.h; ++y) {
    for (int x = 0; x < bitmap.w; ++x) {
      const std::uint8_t* pixel = bitmap.at(x, y);
      if (pixel == nullptr || pixel[2] >= kInkThreshold || pixel[1] >= kInkThreshold ||
          pixel[0] >= kInkThreshold) {
        continue;
      }
      if (box.empty()) {
        box = Bounds{x, y, x, y};
      } else {
        box.left = x < box.left ? x : box.left;
        box.top = y < box.top ? y : box.top;
        box.right = x > box.right ? x : box.right;
        box.bottom = y > box.bottom ? y : box.bottom;
      }
    }
  }
  return box;
}

}  // namespace

TEST(render_text_draws_glyphs) {
  DisplayList list = canvas();
  list.items.push_back(text_run("WWW", 24.0f, 10.0f, 60.0f));

  const Bitmap bitmap = render_display_list(list, 1.0f, &fonts());

  // Three 24-DIP capitals are a few hundred pixels of ink; "any ink at all" would pass on a
  // stray antialiased dot.
  CHECK(count_ink(bitmap) > 200);

  const Bounds box = ink_bounds(bitmap);
  REQUIRE(!box.empty());
  // The run starts at its origin and sits on its baseline: ink to the right of x=10, above
  // y=60 and not below it.
  CHECK(box.left >= 10);
  CHECK(box.left <= 14);
  CHECK(box.bottom <= 61);
  CHECK(box.top < 60 - 12);
  CHECK(box.right > box.left + 30);
}

TEST(render_text_advances_respected) {
  // The same three capitals twice, with only the second character's advance different. The
  // second advance is what places the third glyph, so the right-hand edge of the run has to
  // move by exactly the advance's difference, at twice the scale in pixels.
  GlyphRunItem run = text_run("WWW", 16.0f, 10.0f, 60.0f);
  run.advances_dip = {0.0f, 20.0f, 0.0f};
  DisplayList narrow = canvas();
  narrow.items.push_back(run);

  run.advances_dip = {0.0f, 40.0f, 0.0f};
  DisplayList wide = canvas();
  wide.items.push_back(run);

  const Bitmap a = render_display_list(narrow, 2.0f, &fonts());
  const Bitmap b = render_display_list(wide, 2.0f, &fonts());

  const Bounds box_a = ink_bounds(a);
  const Bounds box_b = ink_bounds(b);
  REQUIRE(!box_a.empty());
  REQUIRE(!box_b.empty());

  // The first glyph is placed at the origin either way, so the left edge does not move.
  CHECK(std::abs(box_b.left - box_a.left) <= 1);
  // Twenty more DIP of advance at scale 2 is forty more pixels of run.
  CHECK(std::abs((box_b.right - box_a.right) - 40) <= 3);
  CHECK(box_b.width() > box_a.width() + 30);
}

TEST(render_text_size_scales_height) {
  DisplayList small_list = canvas();
  small_list.items.push_back(text_run("H", 20.0f, 20.0f, 80.0f));

  DisplayList large_list = canvas();
  large_list.items.push_back(text_run("H", 40.0f, 20.0f, 80.0f));

  const Bounds small_box = ink_bounds(render_display_list(small_list, 1.0f, &fonts()));
  const Bounds large_box = ink_bounds(render_display_list(large_list, 1.0f, &fonts()));
  REQUIRE(!small_box.empty());
  REQUIRE(!large_box.empty());

  // Twice the em size is twice the cap height, give or take the antialiased edges.
  CHECK(std::abs(static_cast<float>(large_box.height()) -
                 2.0f * static_cast<float>(small_box.height())) <= 3.0f);
  CHECK(std::abs(2 * small_box.width() - large_box.width()) <= 3);
  // Both runs sit on the same baseline.
  CHECK(std::abs(large_box.bottom - small_box.bottom) <= 2);
}

TEST(render_text_without_provider_draws_nothing) {
  // The renderer's FontProvider is optional: a caller that has no fonts yet still gets the
  // paths and clips of the page, and the text is skipped rather than guessed at.
  DisplayList list = canvas();
  list.items.push_back(text_run("WWW", 24.0f, 10.0f, 60.0f));

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), bitmap.w * bitmap.h);
}

TEST(render_text_run_transform_rotates_about_origin) {
  // The run's origin and size already carry the object CTM, so `transform` holds only the
  // residual linear part. A vertical flip about the origin has to turn the ink above the
  // baseline into ink below it -- and the origin itself must not move.
  DisplayList upright = canvas();
  upright.items.push_back(text_run("H", 40.0f, 60.0f, 60.0f));

  GlyphRunItem flipped = text_run("H", 40.0f, 60.0f, 60.0f);
  flipped.transform[3] = -1.0f;
  DisplayList upside_down = canvas();
  upside_down.items.push_back(flipped);

  const Bounds upright_box = ink_bounds(render_display_list(upright, 1.0f, &fonts()));
  const Bounds flipped_box = ink_bounds(render_display_list(upside_down, 1.0f, &fonts()));
  REQUIRE(!upright_box.empty());
  REQUIRE(!flipped_box.empty());

  CHECK(upright_box.bottom <= 61);
  CHECK(flipped_box.top >= 59);
  CHECK(std::abs(flipped_box.left - upright_box.left) <= 2);
  CHECK(std::abs(flipped_box.height() - upright_box.height()) <= 3);
}
