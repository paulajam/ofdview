// Pixel tests for the image half of the Direct2D renderer: where a picture lands on the
// page and how the object CTM turns it. The fixture is a flat red PNG, so the assertions
// are about geometry -- where the red is -- and not about resampling, which is a property
// of the interpolation mode rather than of the layout.

#include <cstdint>
#include <cstdlib>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd_fixture.hpp"
#include "pixel.hpp"
#include "render/d2d_device.hpp"
#include "render/image_cache.hpp"
#include "test_framework.hpp"

namespace {

using ofd::DisplayList;
using ofd::ImageItem;
using ofd::ImageRequest;
using ofd::test::Bitmap;
using ofd::test::count_pixels_near;
using ofd::test::render_device;
using ofd::test::render_display_list;

// The canvas every test draws on: 100 x 100 DIP, one pixel per DIP.
DisplayList canvas() {
  DisplayList list;
  list.width_dip = 100.0f;
  list.height_dip = 100.0f;
  return list;
}

// Appends one image item placed at `boundary` under `ctm` (the identity when omitted), and
// the request it indexes. The picture is the 4 x 4 red PNG of ofd_fixture.cpp.
void add_red_image(DisplayList& list, float x, float y, float w, float h,
                   const float ctm[6] = nullptr) {
  list.images.push_back(ImageRequest{"img", ofd::test::encode_png_red_4x4()});
  ImageItem item;
  item.image_index = static_cast<int>(list.images.size()) - 1;
  item.dest_x = x;
  item.dest_y = y;
  item.dest_w = w;
  item.dest_h = h;
  if (ctm != nullptr) {
    for (int i = 0; i < 6; ++i) {
      item.transform[i] = ctm[i];
    }
  }
  list.items.push_back(item);
}

// True when the pixel is the white the canvas was cleared to.
bool is_white(const Bitmap& bitmap, int x, int y) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  if (pixel == nullptr) {
    return false;
  }
  return pixel[0] >= 253 && pixel[1] >= 253 && pixel[2] >= 253;
}

// True when the pixel is the red of the fixture, within the two levels per channel a
// resampled edge may lose.
bool is_red(const Bitmap& bitmap, int x, int y) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  if (pixel == nullptr) {
    return false;
  }
  return std::abs(static_cast<int>(pixel[2]) - 255) <= 2 && pixel[1] <= 2 && pixel[0] <= 2;
}

}  // namespace

TEST(render_image_placed_at_boundary) {
  // A 4 x 4 picture stretched over the 40 x 40 DIP boundary at (10, 10): the whole box
  // turns red, and the page outside it stays white.
  ofd::render::ImageCache cache(render_device());
  DisplayList list = canvas();
  add_red_image(list, 10.0f, 10.0f, 40.0f, 40.0f);

  const Bitmap bitmap = render_display_list(list, 1.0f, nullptr, &cache);

  // Exactly the 40 x 40 pixels of the boundary, and no others: an image stretched with
  // linear interpolation still covers every pixel of its box completely.
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, 2), 40 * 40);

  REQUIRE(bitmap.at(30, 30) != nullptr);
  CHECK(is_red(bitmap, 30, 30));

  // Outside the boundary the page is untouched.
  CHECK(is_white(bitmap, 5, 5));
  CHECK(is_white(bitmap, 55, 30));
  CHECK(is_white(bitmap, 30, 55));
}

TEST(render_image_respects_ctm_rotation) {
  // The picture is written in a boundary at (10, 10) to (30, 30), but the object CTM turns
  // it a quarter turn about (40, 40):
  //   (x, y) -> (-y + 80, x)
  // so the 20 x 20 square is painted at (50, 10)-(70, 30) instead.
  ofd::render::ImageCache cache(render_device());
  DisplayList list = canvas();
  const float quarter_turn[6] = {0.0f, 1.0f, -1.0f, 0.0f, 80.0f, 0.0f};
  add_red_image(list, 10.0f, 10.0f, 20.0f, 20.0f, quarter_turn);

  const Bitmap bitmap = render_display_list(list, 1.0f, nullptr, &cache);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, 2), 20 * 20);
  CHECK(is_red(bitmap, 60, 20));      // inside the turned square
  CHECK(is_white(bitmap, 20, 20));    // where the boundary was written, now empty
  CHECK(is_white(bitmap, 40, 20));    // and the gap between the two
  CHECK(is_white(bitmap, 60, 40));    // past the far edge of the turned square
}
