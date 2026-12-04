// Pixel tests for the path, dash and clip half of the GDI+ backend. Every test builds a display
// list by hand, renders it through the backend -- the export path for most, the window surface for
// the placement test -- and then reads the pixels back, so the assertions describe what a reader of
// the page sees rather than which GDI+ call ran.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <span>
#include <vector>

#include "ofd/display_list.hpp"
#include "pixel.hpp"
#include "render/backend.hpp"
#include "render/gdiplus/gdiplus_backend.hpp"
#include "test_framework.hpp"
#include "window_host.hpp"

namespace {

using ofd::ClipItem;
using ofd::ClipPopItem;
using ofd::DisplayList;
using ofd::PathItem;
using ofd::PathSeg;
using ofd::render::BackendKind;
using ofd::render::Frame;
using ofd::render::GdiPlusBackend;
using ofd::render::PagePlacement;
using ofd::test::Bitmap;
using ofd::test::count_pixels_near;
using ofd::test::MessageWindow;
using ofd::test::render_page_with;

// 0xAARRGGBB, the order the display list carries.
constexpr std::uint32_t kRed = 0xFFFF0000;
constexpr std::uint32_t kGreen = 0xFF00FF00;

// What a channel may differ by and still be called the colour asked for: one step of antialiasing
// coverage would be noise, anything above two is a real difference in geometry.
constexpr int kTol = 2;

DisplayList canvas(float width_dip = 100.0f, float height_dip = 100.0f) {
  DisplayList list;
  list.width_dip = width_dip;
  list.height_dip = height_dip;
  return list;
}

// An axis-aligned rectangle as one closed subpath: move, three lines, close.
std::vector<PathSeg> rect_segs(float left, float top, float right, float bottom) {
  return {
      PathSeg{PathSeg::Kind::MoveTo, {left, top}},
      PathSeg{PathSeg::Kind::LineTo, {right, top}},
      PathSeg{PathSeg::Kind::LineTo, {right, bottom}},
      PathSeg{PathSeg::Kind::LineTo, {left, bottom}},
      PathSeg{PathSeg::Kind::Close, {}},
  };
}

// A straight horizontal line at `y`, as one open subpath.
std::vector<PathSeg> line_segs(float left, float y, float right) {
  return {
      PathSeg{PathSeg::Kind::MoveTo, {left, y}},
      PathSeg{PathSeg::Kind::LineTo, {right, y}},
  };
}

PathItem filled_rect(float left, float top, float right, float bottom, std::uint32_t colour) {
  PathItem path;
  path.segs = rect_segs(left, top, right, bottom);
  path.fill = colour;
  return path;
}

// One page through the GDI+ backend's export path.
Bitmap render(const DisplayList& list) {
  return render_page_with(BackendKind::GdiPlus, list, 1.0f);
}

bool pixel_is(const std::uint8_t* pixel, int r, int g, int bl, int tol = kTol) {
  return pixel != nullptr && std::abs(static_cast<int>(pixel[2]) - r) <= tol &&
         std::abs(static_cast<int>(pixel[1]) - g) <= tol &&
         std::abs(static_cast<int>(pixel[0]) - bl) <= tol;
}

bool is_red(const Bitmap& bitmap, int x, int y) { return pixel_is(bitmap.at(x, y), 255, 0, 0); }

bool is_white(const Bitmap& bitmap, int x, int y) {
  return pixel_is(bitmap.at(x, y), 255, 255, 255);
}

// Two looser readings for a dashed line, where a dash boundary can leave a pixel part-covered: the
// run structure is what the test is about, not the exact coverage of the pixel on the seam.
bool is_ink(const Bitmap& bitmap, int x, int y) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  return pixel != nullptr && pixel[2] > 200 && pixel[1] < 60 && pixel[0] < 60;
}

bool is_bare(const Bitmap& bitmap, int x, int y) {
  const std::uint8_t* const pixel = bitmap.at(x, y);
  return pixel != nullptr && pixel[2] > 240 && pixel[1] > 240 && pixel[0] > 240;
}

// The four bytes of one pixel of a backend surface, whose rows may be padded.
const std::uint8_t* surface_at(const ofd::render::Bitmap& bitmap, int x, int y) {
  if (x < 0 || y < 0 || x >= bitmap.width || y >= bitmap.height ||
      bitmap.stride < bitmap.width * 4) {
    return nullptr;
  }
  return bitmap.pixels.data() +
         static_cast<std::size_t>(y) * static_cast<std::size_t>(bitmap.stride) +
         static_cast<std::size_t>(x) * 4;
}

// Bounding box of the pixels close to the given colour; `empty` when the canvas holds no such
// pixel at all.
struct Bounds {
  int left{0};
  int top{0};
  int right{-1};
  int bottom{-1};
  bool empty() const { return right < left || bottom < top; }
  int width() const { return right - left + 1; }
  int height() const { return bottom - top + 1; }
};

Bounds bounds_of(const Bitmap& bitmap, int r, int g, int bl) {
  Bounds box;
  for (int y = 0; y < bitmap.h; ++y) {
    for (int x = 0; x < bitmap.w; ++x) {
      if (!pixel_is(bitmap.at(x, y), r, g, bl)) {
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

TEST(gdiplus_draws_a_filled_rectangle) {
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap bitmap = render(list);

  CHECK_EQ(bitmap.w, 100);
  CHECK_EQ(bitmap.h, 100);
  CHECK(is_red(bitmap, 30, 30));
  CHECK(is_red(bitmap, 11, 11));
  CHECK(is_red(bitmap, 48, 48));
  CHECK(is_white(bitmap, 5, 5));
  CHECK(is_white(bitmap, 60, 60));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST(gdiplus_even_odd_fill_leaves_a_hole) {
  // One path with two clockwise subpaths: nonzero winds up solid, alternate leaves the middle of
  // the inner rectangle empty.
  PathItem path;
  path.segs = rect_segs(10, 10, 90, 90);
  const std::vector<PathSeg> inner = rect_segs(30, 30, 70, 70);
  path.segs.insert(path.segs.end(), inner.begin(), inner.end());
  path.fill = kRed;

  DisplayList winding = canvas();
  winding.items.push_back(path);
  const Bitmap solid = render(winding);
  CHECK(is_red(solid, 50, 50));

  DisplayList alternate = canvas();
  path.even_odd = true;
  alternate.items.push_back(path);
  const Bitmap holed = render(alternate);
  CHECK(is_white(holed, 50, 50));
  CHECK(is_red(holed, 20, 50));
  CHECK(is_white(holed, 5, 50));
}

TEST(gdiplus_stroke_width_is_applied) {
  DisplayList list = canvas();
  PathItem line;
  // Half-pixel centre so a one-DIP stroke covers one row of pixels rather than two half ones.
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  list.items.push_back(line);

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 50, 50));
  CHECK(is_white(bitmap, 50, 49));
  CHECK(is_white(bitmap, 50, 51));

  // One DIP of stroke is one or two pixels across, not a hairline and not a band.
  const Bounds box = bounds_of(bitmap, 255, 0, 0);
  REQUIRE(!box.empty());
  CHECK(box.height() >= 1);
  CHECK(box.height() <= 2);
  CHECK(std::abs(box.width() - 80) <= kTol);
  CHECK(std::abs(box.left - 10) <= kTol);
}

TEST(gdiplus_dash_pattern_shows_gaps) {
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  line.dash = {4.0f, 4.0f};
  list.items.push_back(line);

  const Bitmap bitmap = render(list);

  // Four DIP on, four DIP off from x = 10: painted at 12, bare at 15, painted again at 20.
  CHECK(is_ink(bitmap, 12, 50));
  CHECK(is_bare(bitmap, 15, 50));
  CHECK(is_ink(bitmap, 20, 50));
  CHECK(is_bare(bitmap, 23, 50));

  // Ten dashes over the eighty pixels of the line, so the row is painted in ten separate runs. An
  // unscaled or ignored dash pattern would be one run, and a pattern that never paints none.
  int runs = 0;
  bool painted_before = false;
  for (int x = 10; x < 90; ++x) {
    const bool painted = is_ink(bitmap, x, 50);
    if (painted && !painted_before) {
      ++runs;
    }
    painted_before = painted;
  }
  CHECK_EQ(runs, 10);
}

TEST(gdiplus_clip_hides_outside_content) {
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 40, 40));
  CHECK(is_red(bitmap, 21, 21));
  CHECK(is_white(bitmap, 10, 10));
  CHECK(is_white(bitmap, 40, 10));
  CHECK(is_white(bitmap, 90, 90));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST(gdiplus_bad_path_is_skipped_not_fatal) {
  // A coordinate no rasteriser should see drops that item and nothing else: the good rectangle
  // after it still paints, so the page never comes back blank.
  DisplayList list = canvas();
  PathItem bad = filled_rect(0, 0, 100, 100, kRed);
  bad.segs[1].x[0] = std::numeric_limits<float>::quiet_NaN();
  list.items.push_back(bad);
  list.items.push_back(filled_rect(10, 10, 30, 30, kRed));

  const Bitmap bitmap = render(list);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 20 * 20);
  CHECK(is_red(bitmap, 20, 20));
  CHECK(is_white(bitmap, 60, 60));
}

TEST(gdiplus_paint_draws_a_page_at_its_placement) {
  // The window surface, not the export: a frame places its page on the target, and the page's
  // zoom and its offset are both scaled by dpi / 96 the way the Direct2D backend scales them.
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  GdiPlusBackend backend;
  REQUIRE(backend.attach(host.get(), 96, 80, 96));

  DisplayList page = canvas();
  page.items.push_back(filled_rect(0, 0, 10, 10, kRed));

  // At (20, 10) DIP and no zoom, the rectangle covers pixels 20..29 of both axes.
  const PagePlacement placed{&page, 20.0f, 10.0f, 1.0f};
  CHECK_EQ(backend.paint(Frame{std::span<const PagePlacement>(&placed, 1), kGreen}), 0);

  ofd::render::Bitmap surface;
  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  CHECK(pixel_is(surface_at(surface, 25, 15), 255, 0, 0));
  CHECK(pixel_is(surface_at(surface, 5, 5), 0, 255, 0));
  CHECK(pixel_is(surface_at(surface, 40, 40), 0, 255, 0));

  // At 2x the page's own pixels and its offset both double, so the same rectangle is twenty
  // pixels across at (40, 20) and the surface behind it is the frame's background.
  const PagePlacement zoomed{&page, 20.0f, 10.0f, 2.0f};
  CHECK_EQ(backend.paint(Frame{std::span<const PagePlacement>(&zoomed, 1), kGreen}), 0);

  REQUIRE(backend.surface_bitmap_for_testing(&surface));
  CHECK(pixel_is(surface_at(surface, 45, 25), 255, 0, 0));
  CHECK(pixel_is(surface_at(surface, 55, 35), 255, 0, 0));
  CHECK(pixel_is(surface_at(surface, 30, 30), 0, 255, 0));
  CHECK(pixel_is(surface_at(surface, 5, 5), 0, 255, 0));
}

TEST(gdiplus_empty_clip_masks_everything) {
  // A clip with no geometry is a boundary nothing can be inside: it masks the whole page out
  // instead of turning into an unclipped region that shows everything.
  DisplayList list = canvas();
  list.items.push_back(ClipItem{});
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render(list);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 0);
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
}

TEST(gdiplus_non_finite_clip_masks_everything) {
  // A clip no rasteriser can trust must never reveal content outside it, so an unrepairable one
  // masks everything out as well.
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  clip.segs[1].x[0] = std::numeric_limits<float>::quiet_NaN();
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render(list);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 0);
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
}

TEST(gdiplus_unclosed_clip_is_popped_at_end) {
  // A clip the list never pops must not leak out of the list: the page is drawn inside it, and
  // whatever the caller draws afterwards is not clipped by it.
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  // No ClipPopItem.

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 40, 40));
  CHECK(is_white(bitmap, 10, 10));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST(gdiplus_clip_pop_without_push_is_ignored) {
  DisplayList list = canvas();
  list.items.push_back(ClipPopItem{});
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 30, 30));
  CHECK(is_white(bitmap, 5, 5));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST(gdiplus_clip_pop_restores_the_page) {
  // The clip goes away with its pop: a rectangle drawn after it paints outside the clip's box.
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(0, 0, 20, 20);
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 20, 20, kRed));
  list.items.push_back(ClipPopItem{});
  list.items.push_back(filled_rect(40, 40, 80, 80, kRed));

  const Bitmap bitmap = render(list);

  CHECK(is_red(bitmap, 10, 10));
  CHECK(is_red(bitmap, 60, 60));
  CHECK(is_white(bitmap, 30, 30));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 20 * 20 + 40 * 40);
}
