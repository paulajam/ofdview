#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd/layout.hpp"
#include "ofd/resources.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"
#include "layout_helpers.hpp"
#include "schema_objects.hpp"
#include "test_framework.hpp"

using ofd::DisplayList;
using ofd::GlyphRunItem;
using ofd::LayoutInput;
using ofd::PathItem;
using ofd::ResourceSet;
using ofd::schema::PathObject;
using ofd::schema::TextObject;

namespace {

// Reads one package entry the way Package::read_entry does; a test supplies its own to
// watch which embedded font the layout asks for, or to make that read fail.
using Fetch = std::function<std::vector<std::byte>(std::string_view)>;

// "aou" written with two-byte UTF-8 letters: three characters in six bytes, so a run
// whose advances were counted in bytes would come out twice as long.
const std::string kTwoByteChars = "\xC3\xA4\xC3\xB6\xC3\xBC";

ofd::schema::CT_TextCode code(std::string text, float x = 0.0f, float y = 0.0f) {
  ofd::schema::CT_TextCode text_code;
  text_code.text = std::move(text);
  text_code.x = x;
  text_code.y = y;
  return text_code;
}

// A text object with the given codes, on font ID "10" at 4 mm.
TextObject text_object(std::vector<ofd::schema::CT_TextCode> codes) {
  TextObject text = test::text_of();
  text.font = "10";
  text.size = 4.0f;
  text.codes = std::move(codes);
  return text;
}

DisplayList layout_texts(const std::vector<TextObject>& texts, const ResourceSet* res = nullptr,
                         Fetch fetch = {}) {
  std::vector<ofd::schema::PageObject> objects(texts.begin(), texts.end());
  const ofd::schema::Page page = test::page_of(std::move(objects));

  LayoutInput in;
  in.content = &page;
  in.res = res;
  in.fetch_entry = std::move(fetch);
  return test::without_page_clip(ofd::layout_page(in));
}

DisplayList layout_text(const TextObject& text, const ResourceSet* res = nullptr, Fetch fetch = {}) {
  return layout_texts({text}, res, std::move(fetch));
}

// The single glyph run a one-object page produces, or nullptr so a REQUIRE at the call
// site reports a layout that produced something else.
const GlyphRunItem* only_run(const DisplayList& list) {
  if (list.items.size() != std::size_t{1}) {
    return nullptr;
  }
  return std::get_if<GlyphRunItem>(&list.items[0]);
}

// A resource set holding one font entry, `base_loc` empty for a system font.
ResourceSet font_resources(std::string base_loc) {
  ResourceSet resources;
  resources.fonts["10"] = ofd::FontRes{"10", "Embedded Sans Regular", "Embedded Sans",
                                      std::move(base_loc)};
  return resources;
}

}  // namespace

// A run is bold or slanted when the text object says so -- `Weight` above 600 and
// `Italic` -- or when the font resource it names is itself the bold or italic face.
// A ramp is written in the object's own frame -- page millimetres from its Boundary origin --
// so the layout adds the Boundary and nothing else. It is one entry per object however many
// codes the object sets, and the object's Alpha multiplies every stop.
TEST(layout_gradient_is_placed_from_the_boundary) {
  TextObject text = text_object({code("ab"), code("cd")});
  text.boundary = ofd::BBox{100.0f, 50.0f, 40.0f, 10.0f};
  text.alpha = 128;
  ofd::schema::CT_AxialShd ramp;
  ramp.start_point = ofd::Pos{2.0f, 3.0f};
  ramp.end_point = ofd::Pos{32.0f, 3.0f};
  ramp.stops.push_back(ofd::schema::GradientStop{0.0f, test::color_of("255 0 0")});
  ramp.stops.push_back(ofd::schema::GradientStop{1.0f, test::color_of("0 0 255")});
  text.fill_color = test::color_of("255 0 0");
  text.fill_color->axial = ramp;

  const DisplayList list = layout_text(text);
  REQUIRE(list.gradients.size() == std::size_t{1});
  const ofd::GradientItem& item = list.gradients[0];
  CHECK_EQ(item.x0, ofd::mm_to_dip(102.0f));
  CHECK_EQ(item.y0, ofd::mm_to_dip(53.0f));
  CHECK_EQ(item.x1, ofd::mm_to_dip(132.0f));
  CHECK_EQ(item.y1, ofd::mm_to_dip(53.0f));
  // The Alpha attribute reaches the stops, not just the fallback colour.
  CHECK_EQ((item.stops[0].bgra >> 24) & 0xFFu, 128u);

  // Both runs of the object point at that one ramp.
  REQUIRE(list.items.size() == std::size_t{2});
  for (const auto& any : list.items) {
    const GlyphRunItem* run = std::get_if<GlyphRunItem>(&any);
    REQUIRE(run != nullptr);
    CHECK_EQ(run->gradient, 0);
  }
}

TEST(layout_hscale_reaches_the_run) {
  TextObject text = text_object({code("ab")});
  text.hscale = 0.64f;
  const DisplayList list = layout_text(text);
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK(std::abs(run->hscale - 0.64f) < 1e-5f);
}

TEST(layout_weight_makes_the_run_bold) {
  TextObject text = text_object({code("ab")});
  text.weight = 700;
  const DisplayList list = layout_text(text, nullptr);
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK(run->bold);
  CHECK(!run->italic);
}

TEST(layout_italic_text_makes_the_run_italic) {
  TextObject text = text_object({code("ab")});
  text.italic = true;
  // The list outlives the run: only_run() points into it.
  const DisplayList list = layout_text(text, nullptr);
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK(run->italic);
  CHECK(!run->bold);
}

TEST(layout_a_bold_font_resource_makes_the_run_bold) {
  // A document that names the face once in its resource table -- FontName="Verdana Bold",
  // Bold="true" -- rather than on every object still wants bold text.
  ResourceSet resources;
  ofd::FontRes font;
  font.id = "10";
  font.font_name = "Verdana Bold";
  font.family_name = "Verdana";
  font.bold = true;
  resources.fonts["10"] = std::move(font);

  const DisplayList list = layout_text(text_object({code("ab")}), &resources);
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK(run->bold);
  CHECK_EQ(run->font_family, std::string("Verdana"));
}

TEST(layout_carries_the_shape_hints_a_font_resource_declares) {
  // 表 44's `Serif` and `FixedWidth` belong to the face, so they travel with the run: a renderer
  // that has to stand in for a family that is not installed needs them to pick a stand-in of the
  // same shape.
  ResourceSet resources;
  ofd::FontRes font;
  font.id = "10";
  font.font_name = "Courier New";
  font.family_name = "Courier New";
  font.serif = true;
  font.fixed_width = true;
  resources.fonts["10"] = std::move(font);

  const DisplayList list = layout_text(text_object({code("ab")}), &resources);
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK(run->fixed_width);
  CHECK(run->serif);
}

TEST(layout_text_single_code_origin_and_size) {
  const DisplayList list = layout_text(text_object({code("Hi", 10.0f, 20.0f)}));

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->utf8, std::string("Hi"));
  CHECK_EQ(run->origin_x, ofd::mm_to_dip(10.0f));
  CHECK_EQ(run->origin_y, ofd::mm_to_dip(20.0f));
  CHECK_EQ(run->size_dip, ofd::mm_to_dip(4.0f));
  // The page box follows the content's own size, converted the same way.
  CHECK_EQ(list.width_dip, ofd::mm_to_dip(210.0f));
  CHECK_EQ(list.height_dip, ofd::mm_to_dip(297.0f));
}

TEST(layout_text_deltax_produces_advances) {
  ofd::schema::CT_TextCode text_code = code("Hi", 0.0f, 0.0f);
  text_code.delta_x = std::vector<float>{2.0f, 3.0f};
  const DisplayList list = layout_text(text_object({text_code}));

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  REQUIRE(run->advances_dip.size() == std::size_t{2});
  CHECK_EQ(run->advances_dip[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(run->advances_dip[1], ofd::mm_to_dip(3.0f));
}

TEST(layout_text_ctm_scales_advances) {
  // DeltaX is in the text object's own millimetre space, so the CTM factor that halves
  // the em has to halve the advance too: otherwise the run draws at half size with
  // full-size spacing.
  ofd::schema::CT_TextCode text_code = code("Hi", 0.0f, 0.0f);
  text_code.delta_x = std::vector<float>{2.0f, 3.0f};
  TextObject text = text_object({text_code});
  ofd::Matrix ctm;
  ctm.a = 0.5f;
  ctm.d = 0.5f;
  text.ctm = ctm;

  const DisplayList list = layout_text(text);
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->size_dip, ofd::mm_to_dip(2.0f));
  REQUIRE(run->advances_dip.size() == std::size_t{2});
  CHECK_EQ(run->advances_dip[0], ofd::mm_to_dip(1.0f));
  CHECK_EQ(run->advances_dip[1], ofd::mm_to_dip(1.5f));
}

TEST(layout_text_missing_deltax_advances_nothing) {
  // 表 46 gives `DeltaX` no default: a character the document wrote no advance for does not move
  // the pen, so the run carries one explicit zero per character rather than a measurement.
  const DisplayList list = layout_text(text_object({code("Hi", 0.0f, 0.0f)}));

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  REQUIRE(run->advances_dip.size() == std::size_t{2});
  CHECK_EQ(run->advances_dip[0], 0.0f);
  CHECK_EQ(run->advances_dip[1], 0.0f);
}

TEST(layout_text_short_deltax_repeats_the_last) {
  // Three characters, two advances: 表 46's list stops, and its last value is the step from there
  // on. The length is the character count, not the six bytes these three letters occupy.
  ofd::schema::CT_TextCode text_code = code(kTwoByteChars, 0.0f, 0.0f);
  text_code.delta_x = std::vector<float>{2.0f, 1.0f};
  const DisplayList list = layout_text(text_object({text_code}));

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  REQUIRE(run->advances_dip.size() == std::size_t{3});
  CHECK_EQ(run->advances_dip[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(run->advances_dip[1], ofd::mm_to_dip(1.0f));
  CHECK_EQ(run->advances_dip[2], ofd::mm_to_dip(1.0f));
}

// 表 46: one value is not an advance for the first character alone -- it is the advance every
// character of the code takes.
TEST(layout_text_a_single_deltax_steps_every_character) {
  ofd::schema::CT_TextCode text_code = code(kTwoByteChars, 0.0f, 0.0f);
  text_code.delta_x = std::vector<float>{2.0f};
  const DisplayList list = layout_text(text_object({text_code}));

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  REQUIRE(run->advances_dip.size() == std::size_t{3});
  CHECK_EQ(run->advances_dip[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(run->advances_dip[1], ofd::mm_to_dip(2.0f));
  CHECK_EQ(run->advances_dip[2], ofd::mm_to_dip(2.0f));
}

// The same for `DeltaY`, whose entries are the steps between rows: one value steps every row.
TEST(layout_text_a_single_deltay_steps_every_row) {
  ofd::schema::CT_TextCode text_code = code("abcd", 0.0f, 0.0f);
  text_code.delta_y = std::vector<float>{4.5f};
  const DisplayList list = layout_text(text_object({text_code}));

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  REQUIRE(run->offsets_y_dip.size() == std::size_t{4});
  CHECK_EQ(run->offsets_y_dip[0], 0.0f);
  CHECK_EQ(run->offsets_y_dip[1], ofd::mm_to_dip(4.5f));
  CHECK_EQ(run->offsets_y_dip[2], ofd::mm_to_dip(9.0f));
  CHECK_EQ(run->offsets_y_dip[3], ofd::mm_to_dip(13.5f));
}

TEST(layout_text_a_written_zero_advance_stays_zero) {
  // 表 46's DeltaX is an offset the document wrote, so a 0 is the offset it wrote: two characters
  // drawn on top of one another (a stamp's overprint, a combining mark over its base). Read as
  // "let the font measure this", the second character marches a whole glyph away from the first.
  ofd::schema::CT_TextCode text_code = code("Hi", 0.0f, 0.0f);
  text_code.delta_x = std::vector<float>{0.0f, 3.0f};
  const DisplayList list = layout_text(text_object({text_code}));

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  REQUIRE(run->advances_dip.size() == std::size_t{2});
  CHECK_EQ(run->advances_dip[0], 0.0f);
  CHECK_EQ(run->advances_dip[1], ofd::mm_to_dip(3.0f));
}

TEST(layout_text_ctm_translates_origin) {
  TextObject text = text_object({code("Hi", 10.0f, 20.0f)});
  ofd::Matrix ctm;
  ctm.e = 5.0f;
  ctm.f = 7.0f;
  text.ctm = ctm;

  const DisplayList list = layout_text(text);
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->origin_x, ofd::mm_to_dip(15.0f));
  CHECK_EQ(run->origin_y, ofd::mm_to_dip(27.0f));
  // A translation moves the origin and leaves the glyph size alone.
  CHECK_EQ(run->size_dip, ofd::mm_to_dip(4.0f));
}

TEST(layout_text_ctm_scales_size) {
  TextObject text = text_object({code("Hi", 10.0f, 20.0f)});
  ofd::Matrix ctm;
  ctm.a = 0.5f;
  ctm.d = 0.5f;
  text.ctm = ctm;

  const DisplayList list = layout_text(text);
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->size_dip, ofd::mm_to_dip(2.0f));
  CHECK_EQ(run->origin_x, ofd::mm_to_dip(5.0f));
  CHECK_EQ(run->origin_y, ofd::mm_to_dip(10.0f));
}

TEST(layout_text_multiple_codes_concatenate) {
  // One text object, two TextCodes: each one is its own run, at its own origin.
  const DisplayList list = layout_texts(
      {text_object({code("A", 0.0f, 0.0f), code("B", 5.0f, 1.0f)}), text_object({code("C")})});

  REQUIRE(list.items.size() == std::size_t{3});
  const GlyphRunItem* first = std::get_if<GlyphRunItem>(&list.items[0]);
  const GlyphRunItem* second = std::get_if<GlyphRunItem>(&list.items[1]);
  const GlyphRunItem* third = std::get_if<GlyphRunItem>(&list.items[2]);
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(third != nullptr);
  CHECK_EQ(first->utf8, std::string("A"));
  CHECK_EQ(second->utf8, std::string("B"));
  CHECK_EQ(second->origin_x, ofd::mm_to_dip(5.0f));
  CHECK_EQ(second->origin_y, ofd::mm_to_dip(1.0f));
  CHECK_EQ(third->utf8, std::string("C"));
}

TEST(layout_color_clamped_in_item) {
  // A CMYK colour written the way a document writes one -- four components -- is the red it
  // names. A component out of range is to_bgra's own clamp, which test_color.cpp pins.
  TextObject text = text_object({code("x", 0.0f, 0.0f)});
  text.fill_color = test::color_of("0 255 255 0");

  const DisplayList list = layout_text(text);
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  // Clamped to c=0, m=1, y=1: red.
  CHECK_EQ(run->color_bgra, 0xFFFF0000u);
}

TEST(layout_text_alpha_attribute_multiplies) {
  // OFD's 0-255 Alpha multiplies the colour's own opacity: white at 128 is half
  // transparent.
  TextObject text = text_object({code("A", 0.0f, 0.0f)});
  text.fill_color = test::color_of("255 255 255");
  text.alpha = 128;

  const DisplayList list = layout_text(text);
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->color_bgra, 0x80FFFFFFu);
}

TEST(layout_page_uses_page_size_when_content_has_none) {
  // A Content.xml without a usable PhysicalBox leaves the size to Document.xml.
  const ofd::schema::Page content = test::page_of({text_object({code("A")})}, std::nullopt);
  ofd::PageInfo page;
  page.width_mm = 100.0f;
  page.height_mm = 50.0f;

  LayoutInput in;
  in.content = &content;
  in.page = &page;
  const DisplayList list = test::without_page_clip(ofd::layout_page(in));

  CHECK_EQ(list.width_dip, ofd::mm_to_dip(100.0f));
  CHECK_EQ(list.height_dip, ofd::mm_to_dip(50.0f));
  CHECK_EQ(list.items.size(), std::size_t{1});
}

TEST(layout_text_font_family_and_embedded_font) {
  // Two text objects sharing one font entry: the file is read once and both runs point
  // at the same entry of embedded_fonts.
  const ResourceSet resources = font_resources("Res/EmbeddedSans.ttf");
  std::vector<std::string> fetched;
  const DisplayList list = layout_texts(
      {text_object({code("A", 0.0f, 0.0f)}), text_object({code("B", 0.0f, 0.0f)})}, &resources,
      [&fetched](std::string_view entry) {
        fetched.emplace_back(entry);
        return std::vector<std::byte>{std::byte{0x00}, std::byte{0x01}, std::byte{0x00}};
      });

  REQUIRE(list.items.size() == std::size_t{2});
  const GlyphRunItem* first = std::get_if<GlyphRunItem>(&list.items[0]);
  const GlyphRunItem* second = std::get_if<GlyphRunItem>(&list.items[1]);
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  CHECK_EQ(first->font_family, std::string("Embedded Sans"));
  CHECK_EQ(first->embedded_font, 0);
  CHECK_EQ(second->embedded_font, 0);
  REQUIRE(list.embedded_fonts.size() == std::size_t{1});
  CHECK_EQ(list.embedded_fonts[0].family_name, std::string("Embedded Sans"));
  CHECK_EQ(list.embedded_fonts[0].bytes.size(), std::size_t{3});
  REQUIRE(fetched.size() == std::size_t{1});
  CHECK_EQ(fetched[0], std::string("Res/EmbeddedSans.ttf"));
  CHECK_EQ(list.degraded_font_count, 0);
}

TEST(layout_text_missing_font_degrades) {
  // No font table at all: the text still lays out, with the family left for the system
  // to choose and the degradation counted.
  const DisplayList list = layout_text(text_object({code("A", 0.0f, 0.0f)}));

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->font_family, std::string());
  CHECK_EQ(run->embedded_font, -1);
  CHECK_EQ(list.degraded_font_count, 1);
}

TEST(layout_text_failed_font_fetch_degrades) {
  // The document names an embedded font the package does not ship: a degraded run, not
  // a failed page.
  const ResourceSet resources = font_resources("Res/Missing.ttf");
  const DisplayList list = layout_text(text_object({code("A", 0.0f, 0.0f)}), &resources,
                                       [](std::string_view) -> std::vector<std::byte> {
                                         throw std::runtime_error("entry not found");
                                       });

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  // The family is still known, so the renderer can try the system font of that name.
  CHECK_EQ(run->font_family, std::string("Embedded Sans"));
  CHECK_EQ(run->embedded_font, -1);
  CHECK(list.embedded_fonts.empty());
  CHECK_EQ(list.degraded_font_count, 1);
}

TEST(layout_text_boundary_offsets_origin) {
  // TextCode coordinates are measured from the object's Boundary, which is where OFD places
  // the object on the page. The CTM is then applied to that composed origin, as it always
  // was.
  TextObject text = text_object({code("x", 0.0f, 4.0f)});
  text.boundary = ofd::BBox{36.0f, 30.0f, 82.5f, 5.8f};
  const DisplayList placed = layout_text(text);
  const GlyphRunItem* run = only_run(placed);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->origin_x, ofd::mm_to_dip(36.0f));
  CHECK_EQ(run->origin_y, ofd::mm_to_dip(34.0f));

  ofd::Matrix translate;
  translate.e = 10.0f;
  translate.f = 20.0f;
  text.ctm = translate;
  const DisplayList moved = layout_text(text);
  const GlyphRunItem* moved_run = only_run(moved);
  REQUIRE(moved_run != nullptr);
  CHECK_EQ(moved_run->origin_x, ofd::mm_to_dip(46.0f));
  CHECK_EQ(moved_run->origin_y, ofd::mm_to_dip(54.0f));
}

TEST(layout_text_deltay_offsets_glyphs) {
  // DeltaY is the advance between glyphs, so the offsets are cumulative: three advances of
  // 4.5 mm put the fourth character 13.5 mm below the first.
  ofd::schema::CT_TextCode text_code = code("abcd", 0.0f, 10.0f);
  text_code.delta_y = std::vector<float>{4.5f, 4.5f, 4.5f};
  const DisplayList list = layout_text(text_object({text_code}));
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  REQUIRE(run->offsets_y_dip.size() == std::size_t{4});
  CHECK_EQ(run->offsets_y_dip[0], 0.0f);
  CHECK_EQ(run->offsets_y_dip[1], ofd::mm_to_dip(4.5f));
  CHECK_EQ(run->offsets_y_dip[2], ofd::mm_to_dip(9.0f));
  CHECK_EQ(run->offsets_y_dip[3], ofd::mm_to_dip(13.5f));
  // The run's own origin does not move: the offsets are per glyph.
  CHECK_EQ(run->origin_y, ofd::mm_to_dip(10.0f));

  // A short list keeps stepping: its last value carries the rows past its end.
  ofd::schema::CT_TextCode short_code = code("abcd");
  short_code.delta_y = std::vector<float>{4.5f, 1.0f};
  const DisplayList short_list = layout_text(text_object({short_code}));
  const GlyphRunItem* short_run = only_run(short_list);
  REQUIRE(short_run != nullptr);
  REQUIRE(short_run->offsets_y_dip.size() == std::size_t{4});
  CHECK_EQ(short_run->offsets_y_dip[1], ofd::mm_to_dip(4.5f));
  CHECK_EQ(short_run->offsets_y_dip[2], ofd::mm_to_dip(5.5f));
  CHECK_EQ(short_run->offsets_y_dip[3], ofd::mm_to_dip(6.5f));
}

TEST(layout_vertical_label_does_not_advance) {
  // A column label carries DeltaY and no DeltaX. Its characters each sit on their own row,
  // so the run must not march to the right with the font's metric -- the empty advance list
  // becomes an explicit all-zero one that the shaper honours literally.
  ofd::schema::CT_TextCode label = code("buy", 0.25f, 3.15f);
  label.delta_y = std::vector<float>{6.35f, 6.35f};
  const DisplayList list = layout_text(text_object({label}));
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  REQUIRE(run->advances_dip.size() == std::size_t{3});
  CHECK_EQ(run->advances_dip[0], 0.0f);
  CHECK_EQ(run->advances_dip[1], 0.0f);
  CHECK_EQ(run->advances_dip[2], 0.0f);
  CHECK(run->advances_are_absolute);
  REQUIRE(run->offsets_y_dip.size() == std::size_t{3});
  CHECK_EQ(run->offsets_y_dip[2], ofd::mm_to_dip(12.7f));

  // A horizontal run writes the same explicit advances: zero is the document's own value here.
  ofd::schema::CT_TextCode horizontal = code("Hi");
  horizontal.delta_x = std::vector<float>{2.0f};
  const DisplayList horizontal_list = layout_text(text_object({horizontal}));
  const GlyphRunItem* horizontal_run = only_run(horizontal_list);
  REQUIRE(horizontal_run != nullptr);
  CHECK(horizontal_run->advances_are_absolute);
  // One written advance, so both characters take it.
  REQUIRE(horizontal_run->advances_dip.size() == std::size_t{2});
  CHECK_EQ(horizontal_run->advances_dip[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(horizontal_run->advances_dip[1], ofd::mm_to_dip(2.0f));
}

TEST(layout_background_template_paints_first) {
  // A Background template's layers paint before the page's own, so the page's content sits on
  // top of them. The page size still comes from the page's content, not the template's.
  PathObject template_path = test::path_of("M 0 0 L 10 0");
  template_path.line_width = 1.0f;
  template_path.stroke = true;
  const ofd::schema::Page background =
      test::page_of({test::layer_of({template_path})}, std::nullopt);
  const ofd::schema::Page page =
      test::page_of({text_object({code("page")})}, ofd::BBox{0.0f, 0.0f, 210.0f, 140.0f});

  LayoutInput in;
  in.content = &page;
  in.templates.push_back(ofd::TemplatePage{&background, ofd::PaintOrder::Background});
  const DisplayList list = test::without_page_clip(ofd::layout_page(in));

  REQUIRE(list.items.size() == std::size_t{2});
  CHECK(std::holds_alternative<PathItem>(list.items[0]));
  CHECK(std::holds_alternative<GlyphRunItem>(list.items[1]));
  CHECK_EQ(list.width_dip, ofd::mm_to_dip(210.0f));
  CHECK_EQ(list.height_dip, ofd::mm_to_dip(140.0f));
}

TEST(layout_keeps_the_spaces_a_text_code_is_written_with) {
  // " AI " as a producer writes it: the leading space has its own advance in DeltaX, and the run
  // must lay out four characters so the Latin starts where the space ends. Trimming the text
  // would apply the space's advance to 'A' and put 'I' inside it.
  ofd::schema::CT_TextCode text_code = code(" AI ");
  text_code.delta_x = std::vector<float>{0.3f, 0.6f, 0.2f};
  const DisplayList list = layout_text(text_object({text_code}));
  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->utf8, std::string(" AI "));
  REQUIRE(run->advances_dip.size() == std::size_t{4});
  CHECK_EQ(run->advances_dip[0], ofd::mm_to_dip(0.3f));
  CHECK_EQ(run->advances_dip[1], ofd::mm_to_dip(0.6f));
  CHECK_EQ(run->advances_dip[2], ofd::mm_to_dip(0.2f));
  // The list ends at the third character: the fourth takes the last written advance.
  CHECK_EQ(run->advances_dip[3], ofd::mm_to_dip(0.2f));
}
