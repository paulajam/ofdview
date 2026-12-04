// Tests for the text half of the GDI+ backend: embedded fonts read out of memory, the chain a run's
// family is resolved through, and where each character lands. Every pixel test draws a hand-built
// display list and reads the ink back, so the assertions describe what a reader of the page sees --
// there is ink, the advances move the glyphs, the size changes the height -- and never a glyph's
// shape, because a font update must not break the build.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd_fixture.hpp"
#include "pixel.hpp"
#include "render/backend.hpp"
#include "render/gdiplus/gdiplus_backend.hpp"
#include "render/gdiplus/gdiplus_fonts.hpp"
#include "test_framework.hpp"

namespace {

using ofd::DisplayList;
using ofd::GlyphRunItem;
using ofd::render::BackendKind;
using ofd::render::GdiPlusBackend;
using ofd::render::GdiPlusFonts;
using ofd::test::Bitmap;
using ofd::test::read_installed_font;
using ofd::test::render_page_with;

// 0xAARRGGBB, opaque black.
constexpr std::uint32_t kBlack = 0xFF000000;

// A pixel is ink when it is clearly darker than the white canvas: antialiased edges are neither, and
// their exact coverage is not what these tests are about.
constexpr int kInkThreshold = 128;

// GDI+ has to be running before a font collection or a face can be made, and it is the backend -- the
// one owner of the process's GDI+ start -- that sees to it. The store tests need nothing else from a
// backend, so one is kept for the whole file rather than made and dropped per test.
void ensure_gdiplus_started() {
  static const GdiPlusBackend backend;
  static_cast<void>(backend);
}

void note_skip(const char* why) { std::printf("  (skipped: %s)\n", why); }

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

// Ink pixels in one canvas row, for the tests that assert a band of the page is untouched.
int row_ink_count(const Bitmap& bitmap, int y) {
  int count = 0;
  for (int x = 0; x < bitmap.w; ++x) {
    const std::uint8_t* pixel = bitmap.at(x, y);
    if (pixel != nullptr && pixel[2] < kInkThreshold && pixel[1] < kInkThreshold &&
        pixel[0] < kInkThreshold) {
      ++count;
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

// One page through a backend that is already made, in the layout the pixel helpers read. A test that
// wants to reset the backend between two pages has to hold the backend itself, which
// render_page_with() does not.
Bitmap render_with(GdiPlusBackend& backend, const DisplayList& list, float scale) {
  ofd::render::Bitmap page;
  std::string error;
  if (!backend.render_page(list, scale, 96, &page, &error)) {
    throw std::runtime_error("rendering the page failed: " + error);
  }
  Bitmap out;
  out.w = page.width;
  out.h = page.height;
  const std::size_t row_bytes = static_cast<std::size_t>(page.width) * 4;
  out.px.resize(row_bytes * static_cast<std::size_t>(page.height));
  for (int y = 0; y < page.height; ++y) {
    std::memcpy(out.px.data() + static_cast<std::size_t>(y) * row_bytes,
                page.pixels.data() + static_cast<std::size_t>(y) *
                                         static_cast<std::size_t>(page.stride),
                row_bytes);
  }
  return out;
}

// The family name a face was resolved to, so a test can say which face the chain answered with.
std::wstring family_of(Gdiplus::Font* face) {
  Gdiplus::FontFamily family;
  if (face == nullptr || face->GetFamily(&family) != Gdiplus::Ok) {
    return {};
  }
  WCHAR name[LF_FACESIZE]{};
  if (family.GetFamilyName(name) != Gdiplus::Ok) {
    return {};
  }
  return std::wstring(name);
}

}  // namespace

TEST(gdiplus_text_draws_ink) {
  DisplayList list = canvas();
  list.items.push_back(text_run("WWW", 24.0f, 10.0f, 60.0f));

  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);

  // Three 24-DIP capitals are a few hundred pixels of ink; "any ink at all" would pass on a stray
  // antialiased dot.
  CHECK(count_ink(bitmap) > 200);

  const Bounds box = ink_bounds(bitmap);
  REQUIRE(!box.empty());
  // The run starts at its origin and sits on its baseline: ink from x=10, above y=60 and not below it.
  // GDI+ insets a glyph by a sixth of the em inside the box it lays it out in, so the first character's
  // left edge is the origin plus that inset and its own side bearing -- a renderer that left the inset
  // in would start the run four pixels further right at this size, which is what the narrow left bound
  // is for. The baseline is pinned the same way: without the face's ascent the ink would sit a line
  // lower, and the run would be drawn from the top of its cell rather than from its baseline.
  CHECK(box.left >= 9);
  CHECK(box.left <= 12);
  CHECK(box.bottom <= 60);
  CHECK(box.bottom >= 56);
  CHECK(box.top < 60 - 12);
  CHECK(box.right > box.left + 40);
}

TEST(gdiplus_text_advances_are_respected) {
  // The same three capitals twice, with only the second character's advance different. The second
  // advance is what places the third glyph, so the right-hand edge of the run has to move by exactly
  // the advance's difference, at twice the scale in pixels.
  GlyphRunItem run = text_run("WWW", 16.0f, 10.0f, 60.0f);
  run.advances_dip = {0.0f, 20.0f, 0.0f};
  DisplayList narrow = canvas();
  narrow.items.push_back(run);

  run.advances_dip = {0.0f, 40.0f, 0.0f};
  DisplayList wide = canvas();
  wide.items.push_back(run);

  const Bounds box_a = ink_bounds(render_page_with(BackendKind::GdiPlus, narrow, 2.0f));
  const Bounds box_b = ink_bounds(render_page_with(BackendKind::GdiPlus, wide, 2.0f));
  REQUIRE(!box_a.empty());
  REQUIRE(!box_b.empty());

  // The first glyph is placed at the origin either way, so the left edge does not move.
  CHECK(std::abs(box_b.left - box_a.left) <= 1);
  // Twenty more DIP of advance at scale 2 is forty more pixels of run.
  CHECK(std::abs((box_b.right - box_a.right) - 40) <= 3);
  CHECK(box_b.width() > box_a.width() + 30);

  // A zero advance means "whatever the font measures", so three explicit zeros and no advance list at
  // all ask for the same layout. A renderer that took the zeros literally would pile all three glyphs
  // onto the origin.
  run.advances_dip = {0.0f, 0.0f, 0.0f};
  DisplayList zeroed = canvas();
  zeroed.items.push_back(run);
  run.advances_dip.clear();
  DisplayList unmeasured = canvas();
  unmeasured.items.push_back(run);

  const Bounds box_zeroed = ink_bounds(render_page_with(BackendKind::GdiPlus, zeroed, 2.0f));
  const Bounds box_unmeasured = ink_bounds(render_page_with(BackendKind::GdiPlus, unmeasured, 2.0f));
  REQUIRE(!box_zeroed.empty());
  REQUIRE(!box_unmeasured.empty());
  CHECK_EQ(box_zeroed.left, box_unmeasured.left);
  CHECK_EQ(box_zeroed.top, box_unmeasured.top);
  CHECK_EQ(box_zeroed.right, box_unmeasured.right);
  CHECK_EQ(box_zeroed.bottom, box_unmeasured.bottom);
}

TEST(gdiplus_text_measured_advance_survives_page_scale) {
  // A run that writes no advances is laid out with what the font measures, and the page transform is
  // what turns those DIP into pixels. A MeasureString that answered in device units -- one that
  // honoured the world transform -- would return an advance already multiplied by the page scale, and
  // every advance would then be multiplied a second time: the run at scale 2 would be four times as
  // wide as the one at scale 1 rather than twice.
  GlyphRunItem run = text_run("WWW", 16.0f, 0.0f, 60.0f);
  run.advances_dip = {0.0f, 0.0f, 0.0f};
  DisplayList list = canvas();
  list.items.push_back(run);

  const Bounds box_one = ink_bounds(render_page_with(BackendKind::GdiPlus, list, 1.0f));
  const Bounds box_two = ink_bounds(render_page_with(BackendKind::GdiPlus, list, 2.0f));
  REQUIRE(!box_one.empty());
  REQUIRE(!box_two.empty());

  // The run starts at x = 0, so the second page pushes the right-hand edge out by exactly the width
  // the first page drew: right2 - right1 = right1 - left1, give or take the side bearing of the first
  // glyph, which is all the left edge holds at this size.
  CHECK(std::abs((box_two.right - box_one.right) - (box_one.right - box_one.left)) <= 2);
  // The same statement in the form that would break first: the run is twice as wide at twice the
  // scale.
  CHECK(std::abs((box_two.right - box_two.left) - 2 * (box_one.right - box_one.left)) <= 3);
}

TEST(gdiplus_text_size_scales_height) {
  DisplayList small_list = canvas();
  small_list.items.push_back(text_run("H", 20.0f, 20.0f, 80.0f));

  DisplayList large_list = canvas();
  large_list.items.push_back(text_run("H", 40.0f, 20.0f, 80.0f));

  const Bounds small_box = ink_bounds(render_page_with(BackendKind::GdiPlus, small_list, 1.0f));
  const Bounds large_box = ink_bounds(render_page_with(BackendKind::GdiPlus, large_list, 1.0f));
  REQUIRE(!small_box.empty());
  REQUIRE(!large_box.empty());

  // Twice the em size is twice the cap height, give or take the antialiased edges.
  CHECK(std::abs(static_cast<float>(large_box.height()) -
                 2.0f * static_cast<float>(small_box.height())) <= 3.0f);
  CHECK(std::abs(2 * small_box.width() - large_box.width()) <= 3);
  // Both runs sit on the same baseline.
  CHECK(std::abs(large_box.bottom - small_box.bottom) <= 2);
}

TEST(gdiplus_text_embedded_font_renders) {
  // A page whose font ships inside it. The bytes are an installed font registered under a family name
  // no system font carries, so the run can only be answered by the collection the renderer filled
  // from the display list.
  const std::vector<std::byte> font = read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }

  const std::string family = "Ofd Embedded Only Sans";
  GlyphRunItem run = text_run("WWW", 24.0f, 10.0f, 60.0f);
  run.font_family = family;
  run.embedded_font = 0;

  DisplayList list = canvas();
  list.embedded_fonts.push_back(ofd::EmbeddedFont{family, font});
  list.items.push_back(run);

  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);
  CHECK(count_ink(bitmap) > 200);
  const Bounds box = ink_bounds(bitmap);
  REQUIRE(!box.empty());
  CHECK(box.left >= 10);
  CHECK(box.left <= 14);
  CHECK(box.bottom <= 61);

  // Ink alone cannot tell the embedded collection from the fallback chain, which answers for an
  // unknown family as well -- and answers for it by drawing tofu, which is ink too. The store
  // resolving the family to the face the file carries, without falling back and without counting a
  // degradation, is what proves the font was registered and used.
  ensure_gdiplus_started();
  GdiPlusFonts store;
  store.add_embedded(family, font);
  bool fell_back = true;
  Gdiplus::Font* const face = store.face_for(run, run.utf8, &fell_back);
  REQUIRE(face != nullptr);
  CHECK(!fell_back);
  CHECK_EQ(store.degraded_count(), 0);

  // Repainting the same page registers the same font again, which must leave the same picture
  // instead of stacking up a second collection.
  const Bitmap repaint = render_page_with(BackendKind::GdiPlus, list, 1.0f);
  const Bounds repaint_box = ink_bounds(repaint);
  CHECK_EQ(count_ink(repaint), count_ink(bitmap));
  CHECK_EQ(repaint_box.left, box.left);
  CHECK_EQ(repaint_box.top, box.top);
  CHECK_EQ(repaint_box.right, box.right);
  CHECK_EQ(repaint_box.bottom, box.bottom);
}

TEST(gdiplus_text_covered_embedded_face_is_used) {
  // The other half of the coverage check: an embedded file that can draw the run must be drawn with,
  // not passed over. Its family is fictitious, so nothing but the registration can answer for it.
  const std::vector<std::byte> font = read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }
  ensure_gdiplus_started();

  const std::string family = "Ofd Embedded Covered Sans";
  GlyphRunItem run = text_run("WWW", 24.0f, 10.0f, 60.0f);
  run.font_family = family;
  run.embedded_font = 0;

  GdiPlusFonts store;
  store.add_embedded(family, font);
  bool fell_back = true;
  Gdiplus::Font* const face = store.face_for(run, run.utf8, &fell_back);
  REQUIRE(face != nullptr);
  // The document's face answered: a check that could not see an embedded font, or that asked a
  // substitute about it, would have rejected this one and moved down the chain.
  CHECK(!fell_back);
  CHECK_EQ(store.degraded_count(), std::size_t{0});

  DisplayList list = canvas();
  list.embedded_fonts.push_back(ofd::EmbeddedFont{family, font});
  list.items.push_back(run);
  CHECK(count_ink(render_page_with(BackendKind::GdiPlus, list, 1.0f)) > 200);

  // And the answer came from the registration rather than from a system font that happened to match:
  // with the registration dropped, the same family is unknown and the chain answers for it.
  store.reset();
  fell_back = false;
  REQUIRE(store.face_for(run, run.utf8, &fell_back) != nullptr);
  CHECK(fell_back);
  CHECK(store.degraded_count() > 0);
}

TEST(gdiplus_text_glyph_less_embedded_subset_falls_back) {
  // An embedded subset that lost its `cmap`: complete enough to register, unable to map a single
  // character. The Direct2D backend drops such a font and rescues the run from the chain, and this is
  // the same document through GDI+ -- which can only give the same answer if it asks about the face
  // the document shipped rather than about whatever substitute it would pick for a family it cannot
  // see, whose glyphs are the substitute's and not the subset's.
  const std::vector<std::byte> font = ofd::test::make_minimal_ttf_without_cmap();
  REQUIRE(!font.empty());
  ensure_gdiplus_started();

  const std::string family = "Ofd Embedded Subset Sans";  // no system font carries it
  GlyphRunItem run = text_run("\xE4\xB8\xAD\xE6\x96\x87", 24.0f, 10.0f, 60.0f);  // CJK
  run.font_family = family;
  run.embedded_font = 0;

  GdiPlusFonts store;
  store.add_embedded(family, font);
  bool fell_back = false;
  Gdiplus::Font* const face = store.face_for(run, run.utf8, &fell_back);
  REQUIRE(face != nullptr);
  // A subset that cannot map the run is passed over: the run is drawn with another family's face and
  // counted, which is what the Direct2D backend reports for the same font.
  CHECK(fell_back);
  CHECK(store.degraded_count() > 0);

  // The page keeps its text. Tofu is ink too, so the ink check is not what tells the two apart -- the
  // two answers above are -- but a run that lost its face entirely would paint nothing at all.
  DisplayList list = canvas();
  list.embedded_fonts.push_back(ofd::EmbeddedFont{family, font});
  list.items.push_back(run);
  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);
  CHECK(count_ink(bitmap) > 100);
}

TEST(gdiplus_text_missing_glyphs_fall_back) {
  // A family that cannot draw the run's characters. GDI+ does no font linking of its own, so without
  // the coverage check the run would be drawn as tofu in the face the document asked for; the chain
  // has to move to a face that maps every character, and say that it did.
  ensure_gdiplus_started();
  GdiPlusFonts store;
  GlyphRunItem run = text_run("\xE4\xB8\xAD\xE6\x96\x87", 24.0f, 10.0f, 60.0f);  // U+4E2D U+6587
  run.font_family = "Consolas";  // installed, and Latin-only

  bool fell_back = false;
  Gdiplus::Font* const face = store.face_for(run, run.utf8, &fell_back);
  REQUIRE(face != nullptr);
  CHECK(fell_back);
  CHECK(store.degraded_count() > 0);
  // The face that answered is not the one the run asked for.
  CHECK(family_of(face) != std::wstring(L"Consolas"));

  // And the run paints: the page keeps its text rather than losing it to a missing face.
  DisplayList list = canvas();
  list.items.push_back(run);
  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);
  CHECK(count_ink(bitmap) > 100);
}

TEST(gdiplus_text_vertical_label_stacks) {
  // A column label is one run whose characters are placed by DeltaY alone: `advances_are_absolute`
  // makes each zero advance mean "no advance", so the three characters stay in one column instead of
  // marching to the right with the font's metric.
  DisplayList list = canvas(200.0f, 170.0f);
  GlyphRunItem run = text_run("WWW", 20.0f, 10.0f, 20.0f);
  run.advances_dip = {0.0f, 0.0f, 0.0f};
  run.advances_are_absolute = true;
  run.offsets_y_dip = {0.0f, 50.0f, 100.0f};
  list.items.push_back(run);

  const Bitmap bitmap = render_page_with(BackendKind::GdiPlus, list, 1.0f);

  const Bounds box = ink_bounds(bitmap);
  REQUIRE(!box.empty());
  CHECK(box.height() > 90);
  // Three rows of ink at the three origins, with white canvas in between: a renderer that ignored
  // the offset would leave everything above y = 30.
  CHECK(box.top < 15);
  CHECK(box.bottom > 105);
  CHECK(count_ink(bitmap) > 100);
  CHECK_EQ(row_ink_count(bitmap, 35), 0);
  CHECK_EQ(row_ink_count(bitmap, 85), 0);
  // The column is one character wide: the absolute zeros moved nothing to the right.
  CHECK(box.width() < 30);
}

TEST(gdiplus_text_survives_reset_document) {
  // A document's fonts go with it, and the next document's page brings its own: registering a font,
  // dropping every registration and registering the same bytes again must leave a face that draws,
  // with nothing pointing at the collection that was destroyed.
  const std::vector<std::byte> font = read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }
  ensure_gdiplus_started();

  const std::string family = "Ofd Embedded Only Sans";
  GlyphRunItem run = text_run("WWW", 24.0f, 10.0f, 60.0f);
  run.font_family = family;
  run.embedded_font = 0;

  GdiPlusFonts store;
  store.add_embedded(family, font);
  bool fell_back = true;
  REQUIRE(store.face_for(run, run.utf8, &fell_back) != nullptr);
  CHECK(!fell_back);

  // Dropped, not merely forgotten: the family is unknown again, so the chain answers for it and the
  // run is counted -- which is also the check that nothing was left pointing at the destroyed
  // collection.
  store.reset();
  CHECK_EQ(store.degraded_count(), std::size_t{0});
  fell_back = false;
  REQUIRE(store.face_for(run, run.utf8, &fell_back) != nullptr);
  CHECK(fell_back);
  CHECK(store.degraded_count() > 0);

  // And registering the same bytes again is a registration, not a second copy of one: the family
  // resolves to the document's face once more.
  store.reset();
  store.add_embedded(family, font);
  fell_back = true;
  Gdiplus::Font* const again = store.face_for(run, run.utf8, &fell_back);
  REQUIRE(again != nullptr);
  CHECK(!fell_back);
  CHECK_EQ(store.degraded_count(), std::size_t{0});

  // The backend drops the fonts with the document, and the next page registers its own again.
  DisplayList list = canvas();
  list.embedded_fonts.push_back(ofd::EmbeddedFont{family, font});
  list.items.push_back(run);

  GdiPlusBackend backend;
  const Bitmap first = render_with(backend, list, 1.0f);
  const Bounds first_box = ink_bounds(first);
  REQUIRE(!first_box.empty());
  CHECK(count_ink(first) > 200);

  backend.reset_document();
  const Bitmap second = render_with(backend, list, 1.0f);
  const Bounds second_box = ink_bounds(second);
  REQUIRE(!second_box.empty());
  CHECK_EQ(second_box.left, first_box.left);
  CHECK_EQ(second_box.top, first_box.top);
  CHECK_EQ(second_box.right, first_box.right);
  CHECK_EQ(second_box.bottom, first_box.bottom);
}


TEST(gdiplus_text_run_transform_rotates_about_origin) {
  // The run's origin and size already carry the object CTM, so `transform` holds only the residual
  // linear part. A vertical flip about the origin has to turn the ink above the baseline into ink
  // below it -- and the origin itself must not move, which is what tells a matrix applied about the
  // origin from one that also translates the run.
  DisplayList upright = canvas();
  upright.items.push_back(text_run("H", 40.0f, 60.0f, 60.0f));

  GlyphRunItem flipped = text_run("H", 40.0f, 60.0f, 60.0f);
  flipped.transform[3] = -1.0f;
  DisplayList upside_down = canvas();
  upside_down.items.push_back(flipped);

  const Bounds upright_box = ink_bounds(render_page_with(BackendKind::GdiPlus, upright, 1.0f));
  const Bounds flipped_box = ink_bounds(render_page_with(BackendKind::GdiPlus, upside_down, 1.0f));
  REQUIRE(!upright_box.empty());
  REQUIRE(!flipped_box.empty());

  CHECK(upright_box.bottom <= 61);
  CHECK(flipped_box.top >= 59);
  CHECK(std::abs(flipped_box.left - upright_box.left) <= 2);
  CHECK(std::abs(flipped_box.height() - upright_box.height()) <= 3);
}


