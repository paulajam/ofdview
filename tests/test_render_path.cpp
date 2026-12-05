// Pixel tests for the path and clip half of the Direct2D renderer. Every test renders a
// display list built by hand into an offscreen bitmap and then looks at the pixels, so the
// assertions describe what a reader of the page sees rather than which Direct2D call ran.

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <vector>

#include <wrl/client.h>

#include "ofd/content.hpp"
#include "ofd/display_list.hpp"
#include "ofd/layout.hpp"
#include "ofd_fixture.hpp"
#include "pixel.hpp"
#include "render/d2d_device.hpp"
#include "render/d2d_factory.hpp"
#include "render/d2d_renderer.hpp"
#include "test_framework.hpp"

namespace {

using ofd::ClipItem;
using ofd::ClipPopItem;
using ofd::DisplayList;
using ofd::PathItem;
using ofd::PathSeg;
using ofd::test::Bitmap;
using ofd::test::count_pixels_near;
using ofd::test::render_display_list;

// 0xAARRGGBB, opaque red.
constexpr std::uint32_t kRed = 0xFFFF0000;

// Tolerance of the whole harness: one channel step of coverage differences would be noise,
// anything above two is a real difference in geometry.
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

bool pixel_near(const Bitmap& b, int x, int y, int r, int g, int bl) {
  const std::uint8_t* p = b.at(x, y);
  if (p == nullptr) {
    return false;
  }
  return std::abs(static_cast<int>(p[2]) - r) <= kTol &&
         std::abs(static_cast<int>(p[1]) - g) <= kTol &&
         std::abs(static_cast<int>(p[0]) - bl) <= kTol;
}

bool is_red(const Bitmap& b, int x, int y) { return pixel_near(b, x, y, 255, 0, 0); }
bool is_white(const Bitmap& b, int x, int y) { return pixel_near(b, x, y, 255, 255, 255); }

// Bounding box of the pixels close to the given colour; `empty` when the canvas holds no
// such pixel at all.
struct Bounds {
  int left{0};
  int top{0};
  int right{-1};
  int bottom{-1};
  bool empty() const { return right < left || bottom < top; }
  int width() const { return right - left + 1; }
  int height() const { return bottom - top + 1; }
};

Bounds bounds_of(const Bitmap& b, int r, int g, int bl) {
  Bounds box;
  for (int y = 0; y < b.h; ++y) {
    for (int x = 0; x < b.w; ++x) {
      if (!pixel_near(b, x, y, r, g, bl)) {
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

TEST_REQUIRES_BACKEND(Direct2D, render_device_creates) {
  ofd::render::D2dDevice device = ofd::render::D2dDevice::create();
  CHECK(device.factory() != nullptr);
  CHECK(device.context() != nullptr);
  // Ending a session that was never opened is part of the contract: the teardown path has
  // no way to tell.
  device.end_draw();
}

// A factory is a device-independent resource: two of them are two objects, and neither needs a
// Direct3D device behind it.
TEST_REQUIRES_BACKEND(Direct2D, render_factory_creates) {
  ofd::render::D2dFactory first = ofd::render::D2dFactory::create();
  CHECK(first.factory() != nullptr);
  CHECK(first.wic() != nullptr);
  ofd::render::D2dFactory second = ofd::render::D2dFactory::create();
  CHECK(second.factory() != nullptr);
  CHECK(second.factory() != first.factory());
}

TEST_REQUIRES_BACKEND(Direct2D, render_device_exposes_what_it_was_built_from) {
  // A window is painted through the context, but its swap chain and back-buffer target have
  // to be made from the same device objects: IDXGIFactory2::CreateSwapChainForHwnd refuses
  // a swap chain built from another DXGI device, and a target on another ID2D1Device is a
  // different resource domain, which would refuse every bitmap the ImageCache hands over.
  ofd::render::D2dDevice device = ofd::render::D2dDevice::create();
  REQUIRE(device.device() != nullptr);
  REQUIRE(device.dxgi_device() != nullptr);

  // device() is the one the context draws with, not merely a device of the same kind --
  // compared as IUnknown, the one interface pointer every interface of an object shares.
  // ID2D1DeviceContext::GetDevice reports nothing but the pointer, so null is the only
  // failure it can show.
  Microsoft::WRL::ComPtr<ID2D1Device> from_context;
  device.context()->GetDevice(from_context.GetAddressOf());
  REQUIRE(from_context != nullptr);
  Microsoft::WRL::ComPtr<IUnknown> exposed;
  Microsoft::WRL::ComPtr<IUnknown> requested;
  REQUIRE(SUCCEEDED(device.device()->QueryInterface(IID_PPV_ARGS(exposed.GetAddressOf()))));
  REQUIRE(SUCCEEDED(from_context->QueryInterface(IID_PPV_ARGS(requested.GetAddressOf()))));
  CHECK(exposed.Get() == requested.Get());

  // dxgi_device() is a DXGI device Direct2D will build a device from, which is what a swap
  // chain and the target on top of it need it for. A pointer to something else, or one that
  // had already been released, is refused here.
  Microsoft::WRL::ComPtr<ID2D1Device> rebuilt;
  CHECK(SUCCEEDED(device.factory()->CreateDevice(device.dxgi_device(),
                                                rebuilt.GetAddressOf())));

  // d3d_device() is the Direct3D device those two faces were queried off, which is what a
  // swap chain is created for. Its own DXGI face is the one already exposed, not a second
  // device of the same kind.
  REQUIRE(device.d3d_device() != nullptr);
  Microsoft::WRL::ComPtr<IDXGIDevice> from_d3d;
  REQUIRE(SUCCEEDED(device.d3d_device()->QueryInterface(
      IID_PPV_ARGS(from_d3d.GetAddressOf()))));
  CHECK(from_d3d.Get() == device.dxgi_device());
}

// The renderer draws through a factory and a target: nothing between it and the page is a
// device, so it can draw on a window surface and on an exported bitmap alike.
TEST_REQUIRES_BACKEND(Direct2D, render_draws_with_a_factory_alone) {
  ofd::render::D2dFactory factory = ofd::render::D2dFactory::create();
  ofd::render::D2dRenderer renderer(*factory.factory());
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));
  ofd::test::WicTarget target = ofd::test::make_wic_target(factory, 100, 100);
  REQUIRE(target.get() != nullptr);
  target.get()->BeginDraw();
  renderer.draw(list, target.get(), 1.0f);
  REQUIRE(SUCCEEDED(target.get()->EndDraw()));
}

TEST_REQUIRES_BACKEND(Direct2D, render_null_target_throws_render_error) {
  ofd::render::D2dDevice device = ofd::render::D2dDevice::create();
  ofd::render::D2dRenderer renderer(*device.factory());
  bool thrown = false;
  try {
    renderer.draw(canvas(), nullptr, 1.0f);
  } catch (const ofd::render::RenderError&) {
    thrown = true;
  }
  CHECK(thrown);
}

TEST_REQUIRES_BACKEND(Direct2D, render_filled_rect_center_pixel) {
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK_EQ(bitmap.w, 100);
  CHECK_EQ(bitmap.h, 100);
  CHECK(is_red(bitmap, 30, 30));
  CHECK(is_red(bitmap, 10, 10));
  CHECK(is_red(bitmap, 49, 49));
  CHECK(is_white(bitmap, 5, 5));
  CHECK(is_white(bitmap, 50, 50));
  CHECK(is_white(bitmap, 80, 80));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST_REQUIRES_BACKEND(Direct2D, render_outside_clip_is_white) {
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(is_red(bitmap, 40, 40));
  CHECK(is_red(bitmap, 20, 20));
  CHECK(is_white(bitmap, 10, 10));
  CHECK(is_white(bitmap, 40, 10));
  CHECK(is_white(bitmap, 90, 90));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);

  // The mask is in page DIP like everything else, so it scales with the canvas.
  const Bitmap doubled = render_display_list(list, 2.0f);
  CHECK_EQ(count_pixels_near(doubled, 255, 0, 0, kTol), 80 * 80);
}

TEST_REQUIRES_BACKEND(Direct2D, render_stroke_width_one_pixel_line) {
  DisplayList list = canvas();
  PathItem line;
  // Half-pixel centre so a one-DIP stroke covers exactly one row of pixels.
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(is_red(bitmap, 50, 50));
  CHECK(is_white(bitmap, 50, 49));
  CHECK(is_white(bitmap, 50, 51));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 80);
}

TEST_REQUIRES_BACKEND(Direct2D, render_even_odd_fill_rule) {
  // One path with two clockwise subpaths: nonzero winds up solid, alternate leaves the
  // middle of the inner rectangle empty.
  PathItem path;
  path.segs = rect_segs(10, 10, 90, 90);
  const std::vector<PathSeg> inner = rect_segs(30, 30, 70, 70);
  path.segs.insert(path.segs.end(), inner.begin(), inner.end());
  path.fill = kRed;

  DisplayList winding = canvas();
  winding.items.push_back(path);
  const Bitmap filled = render_display_list(winding, 1.0f);
  CHECK(is_red(filled, 50, 50));

  DisplayList alternate = canvas();
  path.even_odd = true;
  alternate.items.push_back(path);
  const Bitmap holed = render_display_list(alternate, 1.0f);
  CHECK(is_white(holed, 50, 50));
  CHECK(is_red(holed, 20, 50));
  CHECK(is_white(holed, 5, 50));
}

TEST_REQUIRES_BACKEND(Direct2D, render_dash_pattern_produces_gaps) {
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  line.dash = {4.0f, 4.0f};
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  // Walk the line and count how often it flips between painted and bare. Four on, four off
  // over the eighty pixels from x=10 to x=89 is ten dashes, and so nineteen flips.
  bool previous = is_red(bitmap, 10, 50);
  CHECK(previous);
  int flips = 0;
  for (int x = 11; x < 90; ++x) {
    const bool painted = is_red(bitmap, x, 50);
    if (painted != previous) {
      ++flips;
      previous = painted;
    }
  }
  CHECK_EQ(flips, 19);
  CHECK(is_white(bitmap, 14, 50));
  CHECK(is_red(bitmap, 18, 50));
  CHECK(is_white(bitmap, 86, 50));
}

TEST_REQUIRES_BACKEND(Direct2D, render_path_ctm_scales_dash_lengths) {
  // The CTM scales the dash lengths with the geometry: the same one-DIP 4-on/4-off line
  // under a 2x CTM has to show eight painted and eight bare DIP per period, not four.
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(5, 25.5f, 45);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  line.dash = {4.0f, 4.0f};
  line.transform[0] = 2.0f;
  line.transform[3] = 2.0f;
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  // The CTM puts the line at x=10..89 on rows 50 and 51; eight DIP of dash from x=10 to
  // x=17, eight DIP of gap from x=18 to x=25.
  CHECK(is_red(bitmap, 14, 51));
  CHECK(is_white(bitmap, 22, 51));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 80);

  // Five 16-DIP periods over the eighty-pixel line flip nine times; the unscaled pattern
  // would flip nineteen.
  bool previous = is_red(bitmap, 10, 51);
  CHECK(previous);
  int flips = 0;
  for (int x = 11; x < 90; ++x) {
    const bool painted = is_red(bitmap, x, 51);
    if (painted != previous) {
      ++flips;
      previous = painted;
    }
  }
  CHECK_EQ(flips, 9);
}

TEST_REQUIRES_BACKEND(Direct2D, render_odd_dash_array_repeats_the_whole_array) {
  // A three-length dash list alternates dash and gap, so the whole array repeating is what makes
  // the picture: on 4, off 2, on 1, off 4, on 2, off 1 -- the array's seven DIP -- and then from
  // the top again. That is how SVG, PDF and OFD read the list; pairing the dangling length with
  // a copy of itself would paint on 4, off 2, on 1, off 1 instead, a period of eight and the
  // wrong picture. Direct2D wants an even array, so the array is appended to itself here, which
  // is also why the seven-DIP cycle alternates and the picture repeats every fourteen.
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  line.dash = {4.0f, 2.0f, 1.0f};
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  // The line starts at x = 10 with a four-DIP dash.
  CHECK(is_red(bitmap, 12, 50));
  CHECK(is_white(bitmap, 14, 50));
  CHECK(is_red(bitmap, 16, 50));
  CHECK(is_white(bitmap, 17, 50));
  CHECK(is_red(bitmap, 21, 50));
  CHECK(is_white(bitmap, 23, 50));
  // Seven DIP on, the array is back at its first length, and that length is a dash again.
  CHECK(is_red(bitmap, 24, 50));
  CHECK(is_white(bitmap, 28, 50));
  CHECK(is_red(bitmap, 30, 50));
  CHECK(is_white(bitmap, 31, 50));
  CHECK(is_red(bitmap, 35, 50));
  CHECK(is_white(bitmap, 37, 50));

  // The same point of the picture, fourteen DIP later, is the same picture, all the way along.
  for (int x = 10; x + 14 < 90; ++x) {
    CHECK_EQ(is_red(bitmap, x, 50), is_red(bitmap, x + 14, 50));
  }

  // Six transitions per fourteen DIP from x = 10 to 89, which is 33; the duplicate-last-entry
  // convention gives 39, so this is what tells the two apart.
  bool previous = is_red(bitmap, 10, 50);
  CHECK(previous);
  int flips = 0;
  for (int x = 11; x < 90; ++x) {
    const bool painted = is_red(bitmap, x, 50);
    if (painted != previous) {
      ++flips;
      previous = painted;
    }
  }
  CHECK_EQ(flips, 33);
}

TEST_REQUIRES_BACKEND(Direct2D, render_one_component_fill_is_gray) {
  // OFD writes a gray colour as one component; the content layer reads it as Gray and the layout
  // packs it with the component on all three channels, so the page shows mid-grey ink. Reading
  // the single number as an RGB triple would leave every channel at 0 and paint opaque black.
  pugi::xml_document doc;
  const pugi::xml_node root = ofd::test::parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" FillColor=\"0.5\" "
      "Data=\"M 10 10 L 90 10 L 90 90 L 10 90 Z\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent content = ofd::parse_content(root);
  ofd::LayoutInput in;
  in.content = &content;
  const DisplayList list = ofd::layout_page(in);

  const Bitmap bitmap = render_display_list(list, 1.0f);
  // The path's coordinates are millimetres, so the rectangle is 28 to 255 DIP on both axes.
  CHECK(pixel_near(bitmap, 50, 50, 128, 128, 128));
  CHECK(pixel_near(bitmap, 200, 240, 128, 128, 128));
  // And the page really carries that ink rather than a blank canvas.
  CHECK(count_pixels_near(bitmap, 128, 128, 128, kTol) > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, render_non_finite_ctm_paints_nothing) {
  // A CTM that is not finite cannot place the path anywhere, so the item is dropped just
  // like one with a non-finite coordinate -- no NaN reaches the rasteriser. Every slot of
  // the SVG matrix, with both ways a value stops being finite.
  for (const float bad : {std::numeric_limits<float>::quiet_NaN(),
                          std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity()}) {
    for (int slot = 0; slot < 6; ++slot) {
      DisplayList list = canvas();
      PathItem path = filled_rect(5, 5, 25, 25, kRed);
      path.transform[slot] = bad;
      list.items.push_back(path);

      const Bitmap bitmap = render_display_list(list, 1.0f);

      CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 0);
      CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
    }
  }
}

TEST_REQUIRES_BACKEND(Direct2D, render_empty_clip_masks_everything) {
  // A clip with no geometry is a boundary nothing can be inside: it masks the whole page
  // out instead of turning into an unmasked layer that shows everything.
  DisplayList list = canvas();
  list.items.push_back(ClipItem{});
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 0);
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
}

TEST_REQUIRES_BACKEND(Direct2D, render_non_finite_clip_masks_everything) {
  // A clip no rasteriser can trust must never reveal content outside it, so an unrepairable
  // one masks everything out as well.
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  clip.segs[1].x[0] = std::numeric_limits<float>::quiet_NaN();
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  list.items.push_back(ClipPopItem{});

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 0);
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
}

TEST_REQUIRES_BACKEND(Direct2D, render_scale_2x_doubles_geometry) {
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap one = render_display_list(list, 1.0f);
  const Bitmap two = render_display_list(list, 2.0f);

  CHECK_EQ(two.w, 200);
  CHECK_EQ(two.h, 200);

  const Bounds unit_scale = bounds_of(one, 255, 0, 0);
  const Bounds doubled = bounds_of(two, 255, 0, 0);
  REQUIRE(!unit_scale.empty());
  REQUIRE(!doubled.empty());
  CHECK(std::abs(unit_scale.width() - 40) <= kTol);
  CHECK(std::abs(doubled.width() - 80) <= kTol);
  CHECK(std::abs(doubled.width() - 2 * unit_scale.width()) <= kTol);
  CHECK(std::abs(doubled.left - 2 * unit_scale.left) <= kTol);
  CHECK(std::abs(doubled.top - 2 * unit_scale.top) <= kTol);
}

TEST_REQUIRES_BACKEND(Direct2D, render_empty_display_list_is_blank) {
  const Bitmap bitmap = render_display_list(canvas(), 1.0f);

  CHECK_EQ(bitmap.w, 100);
  CHECK_EQ(count_pixels_near(bitmap, 255, 255, 255, 0), 100 * 100);
}

TEST_REQUIRES_BACKEND(Direct2D, render_path_ctm_scales_geometry) {
  DisplayList list = canvas();
  PathItem path = filled_rect(5, 5, 25, 25, kRed);
  path.transform[0] = 2.0f;
  path.transform[3] = 2.0f;
  list.items.push_back(path);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  const Bounds box = bounds_of(bitmap, 255, 0, 0);
  REQUIRE(!box.empty());
  CHECK(std::abs(box.left - 10) <= kTol);
  CHECK(std::abs(box.top - 10) <= kTol);
  CHECK(std::abs(box.width() - 40) <= kTol);
  CHECK(is_red(bitmap, 30, 30));
  CHECK(is_white(bitmap, 5, 5));
}

TEST_REQUIRES_BACKEND(Direct2D, render_path_ctm_scales_stroke_width) {
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(5, 25, 35);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  // Doubling the CTM doubles the stroke width with the geometry, so the one-DIP line
  // becomes two rows of pixels across sixty columns.
  line.transform[0] = 2.0f;
  line.transform[3] = 2.0f;
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  const Bounds box = bounds_of(bitmap, 255, 0, 0);
  REQUIRE(!box.empty());
  CHECK(std::abs(box.height() - 2) <= kTol);
  CHECK(std::abs(box.left - 10) <= kTol);
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 60 * 2);
}

TEST_REQUIRES_BACKEND(Direct2D, render_clip_pop_without_push_is_ignored) {
  DisplayList list = canvas();
  list.items.push_back(ClipPopItem{});
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(is_red(bitmap, 30, 30));
  CHECK(is_white(bitmap, 5, 5));
}

TEST_REQUIRES_BACKEND(Direct2D, render_unclosed_clip_is_popped_at_end) {
  DisplayList list = canvas();
  ClipItem clip;
  clip.segs = rect_segs(20, 20, 60, 60);
  list.items.push_back(clip);
  list.items.push_back(filled_rect(0, 0, 100, 100, kRed));
  // No ClipPopItem: the layer still has to be popped, or EndDraw fails and the canvas is
  // left half drawn.

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(is_red(bitmap, 40, 40));
  CHECK(is_white(bitmap, 10, 10));
  CHECK_EQ(count_pixels_near(bitmap, 255, 0, 0, kTol), 40 * 40);
}

TEST_REQUIRES_BACKEND(Direct2D, render_draw_composes_caller_translate) {
  // A control paints one page after another by pre-translating the target and asking the
  // renderer for that page. The renderer's DIP-to-pixel scale has to compose with the
  // caller's transform rather than replace it, or every page lands on the first one.
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));

  const Bitmap offset = render_display_list(list, 1.0f, nullptr, nullptr, 20.0f);

  const Bounds box = bounds_of(offset, 255, 0, 0);
  REQUIRE(!box.empty());
  // Moved down by exactly the offset, and nothing else about the page changed.
  CHECK(std::abs(box.top - 30) <= 1);
  CHECK(std::abs(box.bottom - 69) <= 1);
  CHECK(std::abs(box.left - 10) <= kTol);
  CHECK(std::abs(box.width() - 40) <= kTol);
  CHECK(std::abs(box.height() - 40) <= kTol);
  CHECK(is_white(offset, 30, 15));
}

TEST_REQUIRES_BACKEND(Direct2D, render_alpha_paints_the_colour_translucent) {
  // 表34's Alpha is the unit's own opacity: half-alpha red over the white page is pink.
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, 0x80FF0000u));

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(pixel_near(bitmap, 30, 30, 255, 128, 128));
  CHECK(is_white(bitmap, 5, 5));
}

TEST_REQUIRES_BACKEND(Direct2D, render_square_cap_extends_past_the_end) {
  // A Square cap adds half the stroke width beyond each end; a Butt cap stops at the endpoint.
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(20, 50.5f, 80);
  line.stroke = kRed;
  line.stroke_width_dip = 10.0f;
  line.cap = ofd::CapStyle::Square;
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(pixel_near(bitmap, 16, 50, 255, 0, 0));
  CHECK(pixel_near(bitmap, 84, 50, 255, 0, 0));
  CHECK(is_white(bitmap, 12, 50));
  CHECK(is_white(bitmap, 88, 50));
}

TEST_REQUIRES_BACKEND(Direct2D, render_dash_offset_starts_the_pattern_later) {
  // DashOffset 10 on a 10-on/10-off pattern begins in the gap: bare to x = 20, painted 20..30.
  DisplayList list = canvas();
  PathItem line;
  line.segs = line_segs(10, 50.5f, 90);
  line.stroke = kRed;
  line.stroke_width_dip = 1.0f;
  line.dash = {10.0f, 10.0f};
  line.dash_offset_dip = 10.0f;
  list.items.push_back(line);

  const Bitmap bitmap = render_display_list(list, 1.0f);

  CHECK(is_white(bitmap, 12, 50));
  CHECK(pixel_near(bitmap, 25, 50, 255, 0, 0));
  CHECK(is_white(bitmap, 35, 50));
  CHECK(pixel_near(bitmap, 45, 50, 255, 0, 0));
}
