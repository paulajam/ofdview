// The resolution side of the layout pass: what a document's spelling resolves to on the items the
// page draws -- a TextCode's X/Y and advances, 表 45's escapes, 表 46's defaults, 表 47's
// directions and 表 48's glyph lists on the run; 表 34's pen, 表 26/27's colours and the ramps a
// gradient colour carries on the path and the run alike. A test that is about the spelling keeps
// the XML; one that is about a resolved value builds the structs.

#include <cmath>
#include <cstddef>
#include <cstdint>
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
#include "ofd/xml.hpp"
#include "ofd_fixture.hpp"
#include "schema_objects.hpp"
#include "test_framework.hpp"

using ofd::DisplayList;
using ofd::GlyphRunItem;
using ofd::GradientItem;
using ofd::LayoutInput;
using ofd::PathItem;
using ofd::schema::Page;
using ofd::schema::TextObject;

namespace {

// One page of 210 x 297 mm holding `texts` on a Body layer, laid out with no resource tables.
DisplayList layout_texts(const std::vector<TextObject>& texts) {
  std::vector<ofd::schema::PageObject> objects(texts.begin(), texts.end());
  const Page page = test::page_of(std::move(objects));

  LayoutInput in;
  in.content = &page;
  return ofd::layout_page(in);
}

DisplayList layout_text(const TextObject& text) { return layout_texts({text}); }

// The page whose `ofd:Content` holds `children`, parsed by the schema and laid out. A test that is
// about a document spelling uses this, so the spelling it asserts on is the one the parser read.
DisplayList layout_written(std::string_view children) {
  pugi::xml_document doc;
  const pugi::xml_node root = ofd::test::parse_page_root(doc, children);
  REQUIRE(root);
  const Page page = ofd::schema::parse_page(root);

  LayoutInput in;
  in.content = &page;
  return ofd::layout_page(in);
}

// The same page, laid out against `resources`: what a document that references a Font, a ColorSpace
// or a DrawParam needs, and what a reference no table holds must not need.
DisplayList layout_written(std::string_view children, const ofd::ResourceSet& resources) {
  pugi::xml_document doc;
  const pugi::xml_node root = ofd::test::parse_page_root(doc, children);
  REQUIRE(root);
  const Page page = ofd::schema::parse_page(root);

  LayoutInput in;
  in.content = &page;
  in.res = &resources;
  return ofd::layout_page(in);
}

// The `DrawParams` and `ColorSpaces` children a Res document holds, read into the tables the layout
// pass resolves a colour or a pen against.
ofd::ResourceSet resources_written(std::string_view children) {
  pugi::xml_document doc;
  const pugi::xml_node root = ofd::test::parse_res_root(doc, children);
  REQUIRE(root);
  return ofd::parse_resources(root);
}

// One TextCode drawing `text` from `x`, `y`.
ofd::schema::CT_TextCode text_code(std::string text, float x = 0.0f, float y = 0.0f) {
  ofd::schema::CT_TextCode code;
  code.text = std::move(text);
  code.x = x;
  code.y = y;
  return code;
}

// A text object at 4 mm with the given codes, on font ID "10".
TextObject text_object(std::vector<ofd::schema::CT_TextCode> codes) {
  TextObject text = test::text_of("1");
  text.font = "10";
  text.size = 4.0f;
  text.codes = std::move(codes);
  return text;
}

// The `index`-th glyph run of a list, or nullptr so a REQUIRE at the call site reports a layout
// that produced something else.
const GlyphRunItem* run_at(const DisplayList& list, std::size_t index) {
  if (index >= list.items.size()) {
    return nullptr;
  }
  return std::get_if<GlyphRunItem>(&list.items[index]);
}

// The single glyph run a one-code page produces.
const GlyphRunItem* only_run(const DisplayList& list) {
  if (list.items.size() != std::size_t{1}) {
    return nullptr;
  }
  return std::get_if<GlyphRunItem>(&list.items[0]);
}

// The `index`-th path of a list, or nullptr -- the same bounds-checked lookup `run_at` gives a run.
const PathItem* path_at(const DisplayList& list, std::size_t index) {
  if (index >= list.items.size()) {
    return nullptr;
  }
  return std::get_if<PathItem>(&list.items[index]);
}

// The ramp an item's paint refers to, or nullptr when the index names none: a solid paint carries
// -1, and a `REQUIRE` at the call site reports a ramp the item does not have.
const GradientItem* gradient_at(const DisplayList& list, int index) {
  if (index < 0 || static_cast<std::size_t>(index) >= list.gradients.size()) {
    return nullptr;
  }
  return &list.gradients[static_cast<std::size_t>(index)];
}

// Two DIP values that agree to within the rounding of the two ways of computing them: a column's
// row is the run's size added up one step at a time, not one multiplication.
bool near(float actual, float expected) {
  return std::fabs(static_cast<double>(actual) - static_cast<double>(expected)) <= 1e-3;
}

}  // namespace

// CT_Text's own attributes reach the run: `Size` is the em it draws at, the object's `FillColor`
// and 0-255 `Alpha` are the colour it paints, and a TextCode's X/Y is where it starts.
TEST(resolution_parses_text_object) {
  const DisplayList list = layout_written(
      "<ofd:Layer ID=\"1\">"
      "<ofd:TextObject ID=\"5\" Font=\"10\" Size=\"4.2\" FillColor=\"#FF0000\" Alpha=\"128\">"
      "<ofd:TextCode X=\"3\" Y=\"4.5\" DeltaX=\"2.1 2.1\">Hi</ofd:TextCode>"
      "</ofd:TextObject>"
      "<ofd:TextObject ID=\"6\"><ofd:TextCode>bare</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  // The fixture's Area is the page's own box, and one layer holds both objects.
  CHECK_EQ(list.width_dip, ofd::mm_to_dip(210.0f));
  CHECK_EQ(list.height_dip, ofd::mm_to_dip(297.0f));
  REQUIRE(list.items.size() == std::size_t{2});

  const GlyphRunItem* text = run_at(list, 0);
  REQUIRE(text != nullptr);
  CHECK_EQ(text->size_dip, ofd::mm_to_dip(4.2f));
  // Red, at 128/255: the Alpha multiplies the colour's own opacity.
  CHECK_EQ(text->color_bgra, 0x80FF0000u);
  CHECK_EQ(text->utf8, std::string("Hi"));
  CHECK_EQ(text->origin_x, ofd::mm_to_dip(3.0f));
  CHECK_EQ(text->origin_y, ofd::mm_to_dip(4.5f));
  REQUIRE(text->advances_dip.size() == std::size_t{2});
  CHECK_EQ(text->advances_dip[0], ofd::mm_to_dip(2.1f));
  CHECK_EQ(text->advances_dip[1], ofd::mm_to_dip(2.1f));
  // The object carries no CTM, so the run's residual transform is the identity.
  CHECK_EQ(text->transform[0], 1.0f);
  CHECK_EQ(text->transform[1], 0.0f);
  CHECK_EQ(text->transform[2], 0.0f);
  CHECK_EQ(text->transform[3], 1.0f);
  CHECK_EQ(text->transform[4], 0.0f);
  CHECK_EQ(text->transform[5], 0.0f);

  // A text object that names neither Font nor Size keeps the OFD defaults: no family, a 3.5 mm
  // em and opaque black ink.
  const GlyphRunItem* bare = run_at(list, 1);
  REQUIRE(bare != nullptr);
  CHECK_EQ(bare->font_family, std::string());
  CHECK_EQ(bare->size_dip, ofd::mm_to_dip(3.5f));
  CHECK_EQ(bare->color_bgra, 0xFF000000u);
  CHECK_EQ(bare->utf8, std::string("bare"));
  CHECK_EQ(bare->origin_x, 0.0f);
  CHECK_EQ(bare->origin_y, 0.0f);
  CHECK(bare->advances_dip.empty());
}

// 表 46's `DeltaX` is one advance per character. One unusable entry drops the whole list: keeping
// the readable part would shift every glyph after the hole, so the run is left to font metrics.
TEST(resolution_text_deltax_list_parsed) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"4\" DeltaX=\"1.2 3.4\">ab</ofd:TextCode>"
      "</ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"4\" DeltaX=\"1.2 x 3.4\">abc</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{2});
  const GlyphRunItem* listed = run_at(list, 0);
  REQUIRE(listed != nullptr);
  REQUIRE(listed->advances_dip.size() == std::size_t{2});
  CHECK_EQ(listed->advances_dip[0], ofd::mm_to_dip(1.2f));
  CHECK_EQ(listed->advances_dip[1], ofd::mm_to_dip(3.4f));

  const GlyphRunItem* broken = run_at(list, 1);
  REQUIRE(broken != nullptr);
  CHECK(broken->advances_dip.empty());
}

TEST(resolution_parses_multiple_textcodes) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"1\" Y=\"5\" DeltaX=\"2\">one</ofd:TextCode>"
      "<ofd:TextCode X=\"9\" Y=\"15\" DeltaX=\"3 4\">two</ofd:TextCode>"
      "</ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"7\" Y=\"7\">three</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  // Each TextCode is its own run, at its own origin, in document order.
  REQUIRE(list.items.size() == std::size_t{3});
  const GlyphRunItem* first = run_at(list, 0);
  const GlyphRunItem* second = run_at(list, 1);
  const GlyphRunItem* third = run_at(list, 2);
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(third != nullptr);
  CHECK_EQ(first->utf8, std::string("one"));
  CHECK_EQ(first->origin_x, ofd::mm_to_dip(1.0f));
  CHECK_EQ(first->origin_y, ofd::mm_to_dip(5.0f));
  // One written advance for three characters: the rest are left to font metrics, which the
  // non-finite value marks.
  REQUIRE(first->advances_dip.size() == std::size_t{3});
  CHECK_EQ(first->advances_dip[0], ofd::mm_to_dip(2.0f));
  CHECK(!std::isfinite(first->advances_dip[1]));
  CHECK(!std::isfinite(first->advances_dip[2]));

  CHECK_EQ(second->utf8, std::string("two"));
  CHECK_EQ(second->origin_x, ofd::mm_to_dip(9.0f));
  CHECK_EQ(second->origin_y, ofd::mm_to_dip(15.0f));
  REQUIRE(second->advances_dip.size() == std::size_t{3});
  CHECK_EQ(second->advances_dip[0], ofd::mm_to_dip(3.0f));
  CHECK_EQ(second->advances_dip[1], ofd::mm_to_dip(4.0f));
  CHECK(!std::isfinite(second->advances_dip[2]));

  // The second object keeps its own single code: codes never leak across objects.
  CHECK_EQ(third->utf8, std::string("three"));
  CHECK_EQ(third->origin_x, ofd::mm_to_dip(7.0f));
  CHECK(third->advances_dip.empty());
}

// 表 46: "当 X 不出现，则采用上一个 TextCode 的 X 值", and the same for Y. A block of text is written
// as one code per line, each carrying only the coordinate that moved -- so a code that leaves X out
// starts where the code before it started, not at the object's corner.
TEST(resolution_textcode_takes_the_x_and_y_it_leaves_out) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"3\" Y=\"5\">ab</ofd:TextCode>"
      "<ofd:TextCode Y=\"9\">cd</ofd:TextCode>"
      "<ofd:TextCode>ef</ofd:TextCode>"
      "<ofd:TextCode X=\"7\">gh</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{4});
  const GlyphRunItem* first = run_at(list, 0);
  const GlyphRunItem* second = run_at(list, 1);
  const GlyphRunItem* third = run_at(list, 2);
  const GlyphRunItem* fourth = run_at(list, 3);
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(third != nullptr);
  REQUIRE(fourth != nullptr);

  CHECK_EQ(first->origin_x, ofd::mm_to_dip(3.0f));
  CHECK_EQ(first->origin_y, ofd::mm_to_dip(5.0f));
  // Only Y moved, so the new row starts at the column the row above started at.
  CHECK_EQ(second->origin_x, ofd::mm_to_dip(3.0f));
  CHECK_EQ(second->origin_y, ofd::mm_to_dip(9.0f));
  // Neither attribute: both come from the code before it.
  CHECK_EQ(third->origin_x, ofd::mm_to_dip(3.0f));
  CHECK_EQ(third->origin_y, ofd::mm_to_dip(9.0f));
  // Only X moved: the row stays where the code before it put it.
  CHECK_EQ(fourth->origin_x, ofd::mm_to_dip(7.0f));
  CHECK_EQ(fourth->origin_y, ofd::mm_to_dip(9.0f));
}

TEST(resolution_expands_run_length_deltas) {
  // `g <count> <value>` emits the value count times; everything else emits once.
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"0\" DeltaX=\"g 3 2.5 1.5\" DeltaY=\"0 4.5 4.5\">abcd</ofd:TextCode>"
      "</ofd:TextObject>"
      // A group missing its value, one whose count is not a number, and one past the cap all drop
      // the list whole.
      "<ofd:TextObject ID=\"2\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"0\" DeltaX=\"g 2\">ab</ofd:TextCode>"
      "<ofd:TextCode X=\"0\" Y=\"0\" DeltaX=\"g x 1\">ab</ofd:TextCode>"
      "<ofd:TextCode X=\"0\" Y=\"0\" DeltaY=\"g 100001 1\">ab</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{4});
  const GlyphRunItem* expanded = run_at(list, 0);
  REQUIRE(expanded != nullptr);
  REQUIRE(expanded->advances_dip.size() == std::size_t{4});
  CHECK_EQ(expanded->advances_dip[0], ofd::mm_to_dip(2.5f));
  CHECK_EQ(expanded->advances_dip[1], ofd::mm_to_dip(2.5f));
  CHECK_EQ(expanded->advances_dip[2], ofd::mm_to_dip(2.5f));
  CHECK_EQ(expanded->advances_dip[3], ofd::mm_to_dip(1.5f));
  // DeltaY is the advance between rows, so the rows are cumulative: the first written 0 puts the
  // second character on the same row, and the two 4.5 mm advances then step down.
  REQUIRE(expanded->offsets_y_dip.size() == std::size_t{4});
  CHECK_EQ(expanded->offsets_y_dip[0], 0.0f);
  CHECK_EQ(expanded->offsets_y_dip[1], 0.0f);
  CHECK_EQ(expanded->offsets_y_dip[2], ofd::mm_to_dip(4.5f));
  CHECK_EQ(expanded->offsets_y_dip[3], ofd::mm_to_dip(9.0f));

  for (std::size_t index = 1; index < 3; ++index) {
    const GlyphRunItem* broken = run_at(list, index);
    REQUIRE(broken != nullptr);
    CHECK(broken->advances_dip.empty());
  }
  const GlyphRunItem* tall = run_at(list, 3);
  REQUIRE(tall != nullptr);
  CHECK(tall->offsets_y_dip.empty());
}

// 表 45: a character outside the XML encoding's range -- and a space, which the standard also asks
// to be escaped -- is written as a backslash and four hexadecimal digits. Read literally, every
// such document shows the reader its escape instead of its text.
TEST(resolution_textcode_decodes_the_escapes_the_standard_writes) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"4\">\\00B7\\4E2D\\0020OK</ofd:TextCode>"
      "</ofd:TextObject>"
      // A backslash that is not followed by four hexadecimal digits is text, as it always was.
      "<ofd:TextObject ID=\"2\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"4\">a\\b\\12x</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{2});
  const GlyphRunItem* escaped = run_at(list, 0);
  REQUIRE(escaped != nullptr);
  CHECK_EQ(escaped->utf8, std::string("\xC2\xB7\xE4\xB8\xAD OK"));

  const GlyphRunItem* literal = run_at(list, 1);
  REQUIRE(literal != nullptr);
  CHECK_EQ(literal->utf8, std::string("a\\b\\12x"));
}

// " AI " as a producer writes it: the text is the code's own characters, so the run lays out four
// of them and the Latin starts where the leading space ends.
TEST(resolution_keeps_the_spaces_around_a_text_code) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"4\">"
      "<ofd:TextCode> AI </ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->utf8, std::string(" AI "));
}

// 表 47: 阅读方向 is the clockwise angle 0/90/180/270 -- 90 竖排向下, 180 从右往左, 270 从下往上.
// The common generators also write `1` for the 90 case, which is read as what it plainly means. On
// the run, 90 and 270 give the characters rows instead of advances, 180 walks the pen leftwards,
// and `CharDirection` turns each character on its own row.
TEST(resolution_parses_read_and_char_direction) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"3.6\" ReadDirection=\"90\">"
      "<ofd:TextCode X=\"0\" Y=\"3.1\">竖排文字</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"3.6\" ReadDirection=\"1\" CharDirection=\"90\">"
      "<ofd:TextCode X=\"0\" Y=\"3.1\">竖排文字</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"3\" Font=\"10\" Size=\"3.6\" ReadDirection=\"180\">"
      "<ofd:TextCode X=\"30\" Y=\"3.1\">向右往左</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"4\" Font=\"10\" Size=\"3.6\" ReadDirection=\"270\">"
      "<ofd:TextCode X=\"0\" Y=\"30\">自下而上</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"5\" Font=\"10\" Size=\"3.6\">"
      "<ofd:TextCode X=\"0\" Y=\"3.1\">横向文字</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  // The first object is one run of four characters; the second turns each character on its own
  // row, so it is four runs of one.
  REQUIRE(list.items.size() == std::size_t{8});

  // ReadDirection 90 with no CharDirection: the characters keep their upright faces and sit one
  // size below the last, and the run does not march to the right.
  const GlyphRunItem* degrees = run_at(list, 0);
  REQUIRE(degrees != nullptr);
  CHECK_EQ(degrees->utf8, std::string("竖排文字"));
  CHECK(!degrees->sideways);
  CHECK_EQ(degrees->turn, 0);
  REQUIRE(degrees->offsets_y_dip.size() == std::size_t{4});
  CHECK_EQ(degrees->offsets_y_dip[0], 0.0f);
  CHECK(near(degrees->offsets_y_dip[1], ofd::mm_to_dip(3.6f)));
  CHECK(near(degrees->offsets_y_dip[2], ofd::mm_to_dip(7.2f)));
  CHECK(near(degrees->offsets_y_dip[3], ofd::mm_to_dip(10.8f)));
  REQUIRE(degrees->advances_dip.size() == std::size_t{4});
  CHECK(degrees->advances_are_absolute);
  CHECK_EQ(degrees->advances_dip[0], 0.0f);
  CHECK_EQ(degrees->advances_dip[3], 0.0f);

  // ReadDirection `1` is the same 90, and CharDirection 90 lays each character on its side.
  for (std::size_t index = 1; index < 5; ++index) {
    const GlyphRunItem* sideways = run_at(list, index);
    REQUIRE(sideways != nullptr);
    CHECK(sideways->sideways);
    CHECK_EQ(sideways->advances_dip.size(), std::size_t{0});
    REQUIRE(sideways->offsets_y_dip.empty());
    CHECK(near(sideways->origin_x, ofd::mm_to_dip(0.0f)));
    CHECK(near(sideways->origin_y, ofd::mm_to_dip(3.1f) +
                                       ofd::mm_to_dip(3.6f) * static_cast<float>(index - 1)));
  }

  // ReadDirection 180 walks the pen leftwards by one em per character.
  const GlyphRunItem* right_to_left = run_at(list, 5);
  REQUIRE(right_to_left != nullptr);
  REQUIRE(right_to_left->advances_dip.size() == std::size_t{4});
  CHECK(right_to_left->advances_are_absolute);
  for (const float advance : right_to_left->advances_dip) {
    CHECK(near(advance, -ofd::mm_to_dip(3.6f)));
  }
  CHECK(!right_to_left->sideways);
  CHECK_EQ(right_to_left->turn, 0);
  CHECK_EQ(right_to_left->origin_x, ofd::mm_to_dip(30.0f));

  // ReadDirection 270 is a column read upwards: the rows step the other way.
  const GlyphRunItem* bottom_to_top = run_at(list, 6);
  REQUIRE(bottom_to_top != nullptr);
  REQUIRE(bottom_to_top->offsets_y_dip.size() == std::size_t{4});
  CHECK(near(bottom_to_top->offsets_y_dip[1], -ofd::mm_to_dip(3.6f)));
  CHECK(near(bottom_to_top->offsets_y_dip[3], -ofd::mm_to_dip(10.8f)));
  REQUIRE(bottom_to_top->advances_dip.size() == std::size_t{4});
  CHECK(bottom_to_top->advances_are_absolute);
  CHECK(!bottom_to_top->sideways);
  CHECK_EQ(bottom_to_top->origin_y, ofd::mm_to_dip(30.0f));

  // Neither direction: horizontal text, whose advances the font measures.
  const GlyphRunItem* horizontal = run_at(list, 7);
  REQUIRE(horizontal != nullptr);
  CHECK_EQ(horizontal->utf8, std::string("横向文字"));
  CHECK(!horizontal->sideways);
  CHECK_EQ(horizontal->turn, 0);
  CHECK(!horizontal->advances_are_absolute);
  CHECK(horizontal->advances_dip.empty());
  CHECK(horizontal->offsets_y_dip.empty());
}

// `HScale` is how far the glyphs are squeezed horizontally; the advances stay what the document
// wrote, which is what sets a title's characters apart on a narrower face.
TEST(resolution_reads_text_hscale) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"4\" HScale=\"0.64\">"
      "<ofd:TextCode>a</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"4\">"
      "<ofd:TextCode>b</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"3\" Font=\"10\" Size=\"4\" HScale=\"0\">"
      "<ofd:TextCode>c</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{3});
  const GlyphRunItem* squeezed = run_at(list, 0);
  const GlyphRunItem* plain = run_at(list, 1);
  const GlyphRunItem* zero = run_at(list, 2);
  REQUIRE(squeezed != nullptr);
  REQUIRE(plain != nullptr);
  REQUIRE(zero != nullptr);
  CHECK(std::abs(squeezed->hscale - 0.64f) < 1e-5f);
  CHECK_EQ(plain->hscale, 1.0f);
  // A zero would collapse the run: it keeps the default.
  CHECK_EQ(zero->hscale, 1.0f);
}

// 表 45 lets `HScale` run to 8; anything outside (0, 8] is no squeeze at all rather than the
// collapse a 0 would draw or a stretch no face was written for.
TEST(resolution_hscale_out_of_range_is_one) {
  TextObject none = text_object({text_code("a")});
  none.hscale = 0.0f;
  TextObject wide = text_object({text_code("b")});
  wide.hscale = 9.0f;

  const DisplayList list = layout_texts({none, wide});
  REQUIRE(list.items.size() == std::size_t{2});
  const GlyphRunItem* collapsed = run_at(list, 0);
  const GlyphRunItem* stretched = run_at(list, 1);
  REQUIRE(collapsed != nullptr);
  REQUIRE(stretched != nullptr);
  CHECK_EQ(collapsed->hscale, 1.0f);
  CHECK_EQ(stretched->hscale, 1.0f);
}

// `Weight` and `Italic` are CT_Text's own attributes -- 400 and false by default -- and both are
// what a bold or slanted run is made of.
TEST(resolution_reads_text_weight_and_italic) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"4\" Weight=\"700\" Italic=\"true\">"
      "<ofd:TextCode>a</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"4\"><ofd:TextCode>b</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{2});
  const GlyphRunItem* bold = run_at(list, 0);
  REQUIRE(bold != nullptr);
  CHECK_EQ(bold->weight, 700);
  CHECK(bold->bold);
  CHECK(bold->italic);

  const GlyphRunItem* plain = run_at(list, 1);
  REQUIRE(plain != nullptr);
  CHECK_EQ(plain->weight, 400);
  CHECK(!plain->bold);
  CHECK(!plain->italic);
}

// 11.4: the document hands the glyphs over, one entry per range of characters, so the run carries
// the indices it named instead of mapping the characters through the font's table.
TEST(resolution_parses_the_glyphs_a_cgtransform_names) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:FillColor Value=\"0 0 0\"/>"
      "<ofd:CGTransform CodePosition=\"0\" CodeCount=\"3\" GlyphCount=\"3\">"
      "<ofd:Glyphs>9757 1516 3</ofd:Glyphs>"
      "</ofd:CGTransform>"
      "<ofd:CGTransform CodePosition=\"3\" CodeCount=\"2\" GlyphCount=\"2\">"
      "<ofd:Glyphs>42 7</ofd:Glyphs>"
      "</ofd:CGTransform>"
      "<ofd:TextCode DeltaX=\"1 1 1 1\">abcde</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  REQUIRE(run->glyph_ids.size() == std::size_t{5});
  // The first entry covers the first three characters, the second the two after it.
  CHECK_EQ(run->glyph_ids[0], std::uint16_t{9757});
  CHECK_EQ(run->glyph_ids[2], std::uint16_t{3});
  CHECK_EQ(run->glyph_ids[3], std::uint16_t{42});
  CHECK_EQ(run->glyph_ids[4], std::uint16_t{7});
  // One glyph per character: where each one starts needs no saying.
  CHECK(run->glyph_at.empty());
}

// 表 48: `CodeCount` and `GlyphCount` are optional with a default of 1, and a ligature is written
// as two codes and one glyph. An entry that omits `CodeCount` was dropped whole, so a document that
// leans on the default lost the glyphs the layouter handed it.
TEST(resolution_cgtransform_defaults_and_glyph_counts) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      // One character and an omitted `CodeCount`: the default of 1 covers the code exactly, so the
      // glyph the document named is the glyph the run draws.
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:CGTransform CodePosition=\"0\"><ofd:Glyphs>7</ofd:Glyphs></ofd:CGTransform>"
      "<ofd:TextCode X=\"0\" Y=\"4\">a</ofd:TextCode>"
      "</ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"2\" Size=\"4\">"
      "<ofd:CGTransform CodePosition=\"0\" CodeCount=\"2\" GlyphCount=\"1\">"
      "<ofd:Glyphs>42</ofd:Glyphs></ofd:CGTransform>"
      "<ofd:TextCode X=\"0\" Y=\"4\">fl</ofd:TextCode>"
      "</ofd:TextObject>"
      // `GlyphCount` that disagrees with the list is a description of an error: the alignment the
      // rest of the run depends on cannot be trusted, so the entry is dropped. The code is one
      // character and the range covers it exactly, so a kept entry would have drawn `12 13`: the
      // run below is empty only because the entry was dropped.
      "<ofd:TextObject ID=\"3\" Font=\"2\" Size=\"4\">"
      "<ofd:CGTransform CodePosition=\"0\" CodeCount=\"1\" GlyphCount=\"3\">"
      "<ofd:Glyphs>12 13</ofd:Glyphs></ofd:CGTransform>"
      "<ofd:TextCode X=\"0\" Y=\"4\">a</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{3});
  const GlyphRunItem* concise = run_at(list, 0);
  REQUIRE(concise != nullptr);
  REQUIRE(concise->glyph_ids.size() == std::size_t{1});
  CHECK_EQ(concise->glyph_ids[0], std::uint16_t{7});
  CHECK(concise->glyph_at.empty());

  // Two characters, one glyph: the glyph starts at the first of them, and the advance of both
  // characters rides on it.
  const GlyphRunItem* ligature = run_at(list, 1);
  REQUIRE(ligature != nullptr);
  REQUIRE(ligature->glyph_ids.size() == std::size_t{1});
  CHECK_EQ(ligature->glyph_ids[0], std::uint16_t{42});
  REQUIRE(ligature->glyph_at.size() == std::size_t{1});
  CHECK_EQ(ligature->glyph_at[0], std::size_t{0});

  const GlyphRunItem* inconsistent = run_at(list, 2);
  REQUIRE(inconsistent != nullptr);
  CHECK(inconsistent->glyph_ids.empty());
  CHECK(inconsistent->glyph_at.empty());
}

// 表 48 counts `CodePosition` "TextCode 中字符编码的起始位置", and the schema groups each code's
// transforms immediately before it. Read as offsets into the object's whole text, the second code's
// entries landed past their own characters and every glyph index was thrown away.
TEST(resolution_cgtransform_belongs_to_the_textcode_it_precedes) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:CGTransform CodePosition=\"0\" CodeCount=\"2\"><ofd:Glyphs>11 12</ofd:Glyphs>"
      "</ofd:CGTransform>"
      "<ofd:TextCode X=\"0\" Y=\"0\">ab</ofd:TextCode>"
      "<ofd:CGTransform CodePosition=\"0\" CodeCount=\"2\"><ofd:Glyphs>21 22</ofd:Glyphs>"
      "</ofd:CGTransform>"
      "<ofd:TextCode X=\"0\" Y=\"5\">cd</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{2});
  const GlyphRunItem* first = run_at(list, 0);
  const GlyphRunItem* second = run_at(list, 1);
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(first->glyph_ids.size() == std::size_t{2});
  CHECK_EQ(first->glyph_ids[0], std::uint16_t{11});
  CHECK_EQ(first->glyph_ids[1], std::uint16_t{12});
  REQUIRE(second->glyph_ids.size() == std::size_t{2});
  CHECK_EQ(second->glyph_ids[0], std::uint16_t{21});
  CHECK_EQ(second->glyph_ids[1], std::uint16_t{22});
}

// A glyph list that is not a list of indices would put every later character on the wrong glyph, so
// the entry is dropped whole and the run maps its characters instead. Only that first entry is
// something a run can show: a prefix read leniently would still draw the `12` it did read. The
// negative and the omitted `CodePosition` never reach the layout -- the schema rejects them, so no
// entry exists to be dropped downstream -- and the assertions the original made about them (all
// three gone from `glyph_maps`) belong to the parse-level test in Task 9.
TEST(resolution_drops_a_cgtransform_it_cannot_read) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:CGTransform CodePosition=\"0\" CodeCount=\"2\">"
      "<ofd:Glyphs>12 nope</ofd:Glyphs>"
      "</ofd:CGTransform>"
      "<ofd:CGTransform CodePosition=\"-1\" CodeCount=\"2\">"
      "<ofd:Glyphs>12 13</ofd:Glyphs>"
      "</ofd:CGTransform>"
      // No `CodePosition` at all: the entry names no character to start at.
      "<ofd:CGTransform>"
      "<ofd:Glyphs>12 13</ofd:Glyphs>"
      "</ofd:CGTransform>"
      "<ofd:TextCode>ab</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK(run->glyph_ids.empty());
  CHECK(run->glyph_at.empty());
}

// Real e-invoices lean on this: the circled symbol before a capital amount is a PathObject with
// geometry, a LineWidth and no colour at all, and every reader draws it. Losing it leaves a gap in
// the line -- so an unpainted path is stroked in black, while Stroke="false" still suppresses the
// stroke and a declared fill keeps the stroke absent.
TEST(resolution_path_without_a_colour_is_stroked_in_the_default_ink) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Boundary=\"57.5 97.8 5 5\" LineWidth=\"0.5\">"
      "<ofd:AbbreviatedData>M 10.07 5.54 B 10.07 3.04 8.04 1 5.53 1 M 2.3 2.3 L 8.7 8.7"
      "</ofd:AbbreviatedData></ofd:PathObject>"
      "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 1 1\" Stroke=\"false\"/>"
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\" Fill=\"true\" FillColor=\"#FF0000\"/>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{3});

  const PathItem* bare = path_at(list, 0);
  REQUIRE(bare != nullptr);
  REQUIRE(bare->stroke.has_value());
  CHECK_EQ(*bare->stroke, 0xFF000000u);
  CHECK(!bare->fill.has_value());

  const PathItem* suppressed = path_at(list, 1);
  REQUIRE(suppressed != nullptr);
  CHECK(!suppressed->stroke.has_value());
  CHECK(!suppressed->fill.has_value());

  const PathItem* filled = path_at(list, 2);
  REQUIRE(filled != nullptr);
  CHECK(!filled->stroke.has_value());
  REQUIRE(filled->fill.has_value());
}

// 表 35: `Fill` 默认 false. A `FillColor` on an object that never asked to be filled is a colour
// the file wrote and did not ask to show; every sample the standard gives writes `Fill="true"` on
// the shapes it means to fill. The pen is the other default -- `Stroke` is true and its colour
// black -- so a path that asked for neither still gets its line.
TEST(resolution_fills_a_path_only_when_it_asks_to_be_filled) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:DrawParams>"
      "<ofd:DrawParam ID=\"2\"><ofd:FillColor Value=\"0 255 0\"/></ofd:DrawParam>"
      "</ofd:DrawParams>");

  const DisplayList list = layout_written(
      "<ofd:Layer>"
      // A colour, but no `Fill="true"`: not filled, and stroked in the default ink instead.
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" FillColor=\"#FF0000\"/>"
      // The flag and a colour: filled, and no default pen, because the object named a colour of
      // its own and that colour is not a stroke.
      "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 1 1\" Fill=\"true\" FillColor=\"#FF0000\"/>"
      // The flag alone: the fill colour comes from the draw parameter the object names.
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\" Fill=\"true\" DrawParam=\"2\"/>"
      // The flag with no colour anywhere: 表35's default fill colour is transparent, so nothing
      // fills; the pen is the default ink.
      "<ofd:PathObject ID=\"4\" Data=\"M 0 0 L 1 1\" Fill=\"true\"/>"
      // Explicitly off, whatever colour it carries.
      "<ofd:PathObject ID=\"5\" Data=\"M 0 0 L 1 1\" Fill=\"false\" FillColor=\"#FF0000\"/>"
      "</ofd:Layer>",
      resources);

  REQUIRE(list.items.size() == std::size_t{5});

  const PathItem* colourless_fill = path_at(list, 0);
  REQUIRE(colourless_fill != nullptr);
  CHECK(!colourless_fill->fill.has_value());
  REQUIRE(colourless_fill->stroke.has_value());
  CHECK_EQ(*colourless_fill->stroke, 0xFF000000u);

  const PathItem* filled = path_at(list, 1);
  REQUIRE(filled != nullptr);
  REQUIRE(filled->fill.has_value());
  CHECK_EQ(*filled->fill, 0xFFFF0000u);
  CHECK(!filled->stroke.has_value());

  const PathItem* inherited = path_at(list, 2);
  REQUIRE(inherited != nullptr);
  REQUIRE(inherited->fill.has_value());
  CHECK_EQ(*inherited->fill, 0xFF00FF00u);

  // 表35's other default: `Stroke` is true and `StrokeColor` black, so a path that asks only for a
  // fill -- and names no colour for it -- is the black outline of its own shape.
  const PathItem* transparent = path_at(list, 3);
  REQUIRE(transparent != nullptr);
  CHECK(!transparent->fill.has_value());
  REQUIRE(transparent->stroke.has_value());
  CHECK_EQ(*transparent->stroke, 0xFF000000u);

  const PathItem* off = path_at(list, 4);
  REQUIRE(off != nullptr);
  CHECK(!off->fill.has_value());
}

// 表34: the unit's own LineWidth/Cap/Join/MiterLimit/DashOffset override the draw parameter's, and
// a field the parameter leaves out comes from the one its `Relative` names.
TEST(resolution_pen_style_comes_from_the_object_then_its_draw_param) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:DrawParams>"
      "<ofd:DrawParam ID=\"30\" LineWidth=\"0.9\" Cap=\"Round\" Relative=\"31\"/>"
      "<ofd:DrawParam ID=\"31\" Join=\"Bevel\" MiterLimit=\"7\" DashPattern=\"2 3\" "
      "DashOffset=\"0.5\"/>"
      "</ofd:DrawParams>");

  const DisplayList list = layout_written(
      "<ofd:Layer DrawParam=\"30\">"
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 0\"/>"
      "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 1 0\" LineWidth=\"3\" Cap=\"Square\" "
      "Join=\"Bevel\" MiterLimit=\"2.5\" DashOffset=\"1.5\" Alpha=\"40\"/>"
      "</ofd:Layer>",
      resources);

  REQUIRE(list.items.size() == std::size_t{2});

  const PathItem* inherited = path_at(list, 0);
  REQUIRE(inherited != nullptr);
  CHECK_EQ(inherited->stroke_width_dip, ofd::mm_to_dip(0.9f));
  CHECK(inherited->cap == ofd::CapStyle::Round);
  CHECK(inherited->join == ofd::JoinStyle::Bevel);
  CHECK_EQ(inherited->miter_limit, 7.0f);
  // "2 3" is a dash and a gap in the object's millimetres, which the item carries in DIP.
  REQUIRE(inherited->dash.size() == std::size_t{2});
  CHECK_EQ(inherited->dash[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(inherited->dash[1], ofd::mm_to_dip(3.0f));
  CHECK_EQ(inherited->dash_offset_dip, ofd::mm_to_dip(0.5f));
  // The parameter names no colour of either kind, and the unit's default Alpha of 255 keeps the
  // standard's black ink opaque.
  REQUIRE(inherited->stroke.has_value());
  CHECK_EQ(*inherited->stroke, 0xFF000000u);

  const PathItem* own = path_at(list, 1);
  REQUIRE(own != nullptr);
  CHECK_EQ(own->stroke_width_dip, ofd::mm_to_dip(3.0f));
  CHECK(own->cap == ofd::CapStyle::Square);
  CHECK(own->join == ofd::JoinStyle::Bevel);
  CHECK_EQ(own->miter_limit, 2.5f);
  CHECK_EQ(own->dash_offset_dip, ofd::mm_to_dip(1.5f));
  // Alpha 40 of 255 over the same ink: the ink's own opacity is what the word's top byte carries.
  REQUIRE(own->stroke.has_value());
  CHECK_EQ(*own->stroke, 0x28000000u);
  // A field the object leaves out is the chain's, not the object's.
  REQUIRE(own->dash.size() == std::size_t{2});
  CHECK_EQ(own->dash[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(own->dash[1], ofd::mm_to_dip(3.0f));
}

// A draw parameter can stand on another one: `Relative` names the base, and whatever the parameter
// itself leaves out comes from it. The base itself may stand on a third.
TEST(resolution_draw_param_relative_supplies_what_is_unset) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:DrawParams>"
      "<ofd:DrawParam ID=\"1\"><ofd:FillColor Value=\"255 0 0\"/>"
      "<ofd:StrokeColor Value=\"0 0 255\"/></ofd:DrawParam>"
      "<ofd:DrawParam ID=\"2\" Relative=\"1\" LineWidth=\"2\"/>"
      "<ofd:DrawParam ID=\"3\" Relative=\"2\"><ofd:StrokeColor Value=\"0 255 0\"/></ofd:DrawParam>"
      // A cycle must not spin: the lookups all answer, and nothing is found.
      "<ofd:DrawParam ID=\"4\" Relative=\"5\"/><ofd:DrawParam ID=\"5\" Relative=\"4\"/>"
      "</ofd:DrawParams>");

  const DisplayList list = layout_written(
      "<ofd:Layer ID=\"1\" DrawParam=\"2\">"
      "<ofd:TextObject ID=\"2\" Font=\"1\" Size=\"7\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">a</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>"
      "<ofd:Layer ID=\"2\" DrawParam=\"3\">"
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\"/>"
      "</ofd:Layer>"
      "<ofd:Layer ID=\"3\" DrawParam=\"4\">"
      "<ofd:TextObject ID=\"4\" Font=\"1\" Size=\"7\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">b</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>",
      resources);

  REQUIRE(list.items.size() == std::size_t{3});

  // Layer 1 names a parameter with no colours of its own: the base's red and blue answer.
  const GlyphRunItem* inherited = run_at(list, 0);
  REQUIRE(inherited != nullptr);
  CHECK_EQ(inherited->color_bgra, 0xFFFF0000u);

  // The path takes both colours through the chain, the one its own parameter sets winning.
  const PathItem* path = path_at(list, 1);
  REQUIRE(path != nullptr);
  REQUIRE(path->stroke.has_value());
  CHECK_EQ(*path->stroke, 0xFF00FF00u);

  // Two parameters that stand on each other find nothing, and the text stays black.
  const GlyphRunItem* cycle = run_at(list, 2);
  REQUIRE(cycle != nullptr);
  CHECK_EQ(cycle->color_bgra, 0xFF000000u);
}

// A path with no stroke colour of its own takes the draw parameter's, which is what the schema's
// `Relative` and the layer attribute are for. Its fill is a different matter: CT_Path's `Fill`
// defaults to false, so a path that writes neither a fill colour nor the flag is the pen stroke it
// looks like -- the rings of a stamp -- and only a path that asks to be filled takes the fill.
TEST(resolution_path_takes_its_colours_from_the_draw_param) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:DrawParams><ofd:DrawParam ID=\"2\">"
      "<ofd:FillColor Value=\"255 0 0\"/><ofd:StrokeColor Value=\"0 0 255\"/>"
      "</ofd:DrawParam></ofd:DrawParams>");

  const DisplayList list = layout_written(
      "<ofd:Layer ID=\"1\" DrawParam=\"2\">"
      "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\" Fill=\"true\"/>"
      "<ofd:PathObject ID=\"4\" Data=\"M 0 0 L 1 1\" Stroke=\"false\" Fill=\"true\"/>"
      "<ofd:PathObject ID=\"5\" Data=\"M 0 0 L 1 1\" FillColor=\"0 255 0\"/>"
      "</ofd:Layer>",
      resources);

  REQUIRE(list.items.size() == std::size_t{4});

  // A plain path: stroked with the parameter's blue, and not filled, because it never asked to be.
  const PathItem* plain = path_at(list, 0);
  REQUIRE(plain != nullptr);
  REQUIRE(plain->stroke.has_value());
  CHECK_EQ(*plain->stroke, 0xFF0000FFu);
  CHECK(!plain->fill.has_value());

  // `Fill="true"`: the parameter's red is the fill.
  const PathItem* asked = path_at(list, 1);
  REQUIRE(asked != nullptr);
  REQUIRE(asked->fill.has_value());
  CHECK_EQ(*asked->fill, 0xFFFF0000u);
  REQUIRE(asked->stroke.has_value());

  // `Stroke="false"` takes the inherited stroke away; the fill stays.
  const PathItem* unstroked = path_at(list, 2);
  REQUIRE(unstroked != nullptr);
  CHECK(!unstroked->stroke.has_value());
  REQUIRE(unstroked->fill.has_value());

  // A fill colour with no `Fill="true"` is not a fill: 表35 makes the flag the switch, so the
  // object keeps the parameter's pen and paints no fill at all.
  const PathItem* own_fill = path_at(list, 3);
  REQUIRE(own_fill != nullptr);
  CHECK(!own_fill->fill.has_value());
  REQUIRE(own_fill->stroke.has_value());
  CHECK_EQ(*own_fill->stroke, 0xFF0000FFu);
}

// CT_GraphicUnit's `DrawParam` names a draw parameter by ID. An object's own width wins over the
// referenced parameter, an unknown ID and a parameter that declares no width keep the standard's
// default, and without the resource tables no reference resolves at all.
TEST(resolution_resolves_drawparam_reference) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:DrawParams><ofd:DrawParam ID=\"10\" LineWidth=\"0.5\"/>"
      "<ofd:DrawParam ID=\"11\"/></ofd:DrawParams>");

  constexpr std::string_view page_xml =
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" DrawParamID=\"10\" Data=\"M 0 0 L 1 1\"/>"
      // The object's own LineWidth wins over the referenced draw parameter.
      "<ofd:PathObject ID=\"2\" DrawParamID=\"10\" LineWidth=\"0.9\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"3\" DrawParamID=\"missing\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"4\" DrawParamID=\"11\" Data=\"M 0 0 L 1 1\"/>"
      "</ofd:Layer>";

  const DisplayList list = layout_written(page_xml, resources);
  REQUIRE(list.items.size() == std::size_t{4});

  const PathItem* inherited = path_at(list, 0);
  REQUIRE(inherited != nullptr);
  CHECK_EQ(inherited->stroke_width_dip, ofd::mm_to_dip(0.5f));

  const PathItem* own = path_at(list, 1);
  REQUIRE(own != nullptr);
  CHECK_EQ(own->stroke_width_dip, ofd::mm_to_dip(0.9f));

  const PathItem* unknown = path_at(list, 2);
  REQUIRE(unknown != nullptr);
  CHECK_EQ(unknown->stroke_width_dip, ofd::mm_to_dip(0.353f));

  // A draw parameter that declares no LineWidth of its own keeps the OFD default.
  const PathItem* bare_param = path_at(list, 3);
  REQUIRE(bare_param != nullptr);
  CHECK_EQ(bare_param->stroke_width_dip, ofd::mm_to_dip(0.353f));

  // Without the resource tables the reference cannot be resolved, so the default stays.
  const DisplayList unresolved = layout_written(page_xml);
  const PathItem* plain = path_at(unresolved, 0);
  REQUIRE(plain != nullptr);
  CHECK_EQ(plain->stroke_width_dip, ofd::mm_to_dip(0.353f));
}

// CT_GraphicUnit's `DrawParam` is the standard's spelling on a path or on the layer that holds it,
// and `DrawParamID` is what some generators write instead. Both name the same table entry.
TEST(resolution_reads_the_standard_drawparam_attribute) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:DrawParams><ofd:DrawParam ID=\"10\" LineWidth=\"0.7\"/>"
      "<ofd:DrawParam ID=\"11\" LineWidth=\"1.4\"/></ofd:DrawParams>");

  const DisplayList list = layout_written(
      // The layer's draw parameter reaches the paths that name none of their own.
      "<ofd:Layer DrawParam=\"10\">"
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"2\" DrawParam=\"11\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"3\" LineWidth=\"0.2\" Data=\"M 0 0 L 1 1\"/>"
      // A write-protected generator spells it DrawParamID.
      "<ofd:PathObject ID=\"4\" DrawParamID=\"11\" Data=\"M 0 0 L 1 1\"/>"
      "</ofd:Layer>",
      resources);

  REQUIRE(list.items.size() == std::size_t{4});

  const PathItem* from_layer = path_at(list, 0);
  REQUIRE(from_layer != nullptr);
  CHECK_EQ(from_layer->stroke_width_dip, ofd::mm_to_dip(0.7f));

  const PathItem* own = path_at(list, 1);
  REQUIRE(own != nullptr);
  CHECK_EQ(own->stroke_width_dip, ofd::mm_to_dip(1.4f));

  const PathItem* own_width = path_at(list, 2);
  REQUIRE(own_width != nullptr);
  CHECK_EQ(own_width->stroke_width_dip, ofd::mm_to_dip(0.2f));

  const PathItem* legacy = path_at(list, 3);
  REQUIRE(legacy != nullptr);
  CHECK_EQ(legacy->stroke_width_dip, ofd::mm_to_dip(1.4f));
}

// CT_DrawParam carries a FillColor and a StrokeColor, and a layer that names one gives those
// colours to the objects in it. A stamp is written this way: the ring, the star and the curved text
// all take the red the layer's draw parameter names, and a reader that only reads the width paints
// the text black.
TEST(resolution_text_takes_the_colour_of_the_layer_draw_param) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:DrawParams><ofd:DrawParam ID=\"2\"><ofd:FillColor Value=\"255 0 0\"/></ofd:DrawParam>"
      "<ofd:DrawParam ID=\"3\"><ofd:FillColor Value=\"0 128 0\"/></ofd:DrawParam>"
      "</ofd:DrawParams>");

  const DisplayList list = layout_written(
      "<ofd:Layer ID=\"1\" DrawParam=\"2\">"
      "<ofd:TextObject ID=\"2\" Font=\"1\" Size=\"7\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">a</ofd:TextCode></ofd:TextObject>"
      // Its own FillColor beats the layer's draw parameter.
      "<ofd:TextObject ID=\"3\" Font=\"1\" Size=\"7\" FillColor=\"0 0 255\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">b</ofd:TextCode></ofd:TextObject>"
      // Its own draw parameter beats the layer's, and a `Color` element is a fill too.
      "<ofd:TextObject ID=\"4\" Font=\"1\" Size=\"7\" DrawParam=\"3\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">c</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>",
      resources);

  REQUIRE(list.items.size() == std::size_t{3});
  const GlyphRunItem* inherited = run_at(list, 0);
  REQUIRE(inherited != nullptr);
  CHECK_EQ(inherited->color_bgra, 0xFFFF0000u);

  const GlyphRunItem* own_colour = run_at(list, 1);
  REQUIRE(own_colour != nullptr);
  CHECK_EQ(own_colour->color_bgra, 0xFF0000FFu);

  const GlyphRunItem* own_param = run_at(list, 2);
  REQUIRE(own_param != nullptr);
  CHECK_EQ(own_param->color_bgra, 0xFF008000u);
}

// CT_Color carries an `Alpha` of its own, separate from the object's: a stroke written
// `<ofd:StrokeColor Value="0 0 0" Alpha="0"/>` is invisible, and a page that relied on that would
// show a line the document took out.
TEST(resolution_reads_a_colour_alpha) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\" Stroke=\"true\" Data=\"M 0 0 L 1 1\">"
      "<ofd:FillColor Value=\"0 0 0\" Alpha=\"0\"/>"
      "<ofd:StrokeColor Value=\"1 0 0\" Alpha=\"128\"/>"
      "</ofd:PathObject>"
      "<ofd:PathObject ID=\"2\" Stroke=\"true\" Data=\"M 0 0 L 1 1\">"
      "<ofd:StrokeColor Value=\"1 0 0\"/>"
      "</ofd:PathObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{2});

  const PathItem* faded = path_at(list, 0);
  REQUIRE(faded != nullptr);
  REQUIRE(faded->fill.has_value());
  // Alpha 0: the fill is black at no opacity at all.
  CHECK_EQ(*faded->fill, 0x00000000u);
  REQUIRE(faded->stroke.has_value());
  // 128 of 255 is the half-transparent red the document asked for.
  CHECK_EQ(*faded->stroke, 0x80FF0000u);

  const PathItem* opaque = path_at(list, 1);
  REQUIRE(opaque != nullptr);
  REQUIRE(opaque->stroke.has_value());
  CHECK_EQ(*opaque->stroke, 0xFFFF0000u);
}

// 表 27: a colour's components are written in hex -- one per channel -- or as a decimal list, and
// both spellings still read as the colour they name.
TEST(resolution_parses_hex_component_colours) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"4\">"
      "<ofd:FillColor Value=\"#ee #20 #25\" ColorSpace=\"1\"/>"
      "<ofd:TextCode>a</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"4\">"
      "<ofd:FillColor Value=\"#0 #0 #0\"/>"
      "<ofd:TextCode>b</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"3\" Font=\"10\" Size=\"4\">"
      "<ofd:FillColor Value=\"#FF0000\"/>"
      "<ofd:TextCode>c</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"4\" Font=\"10\" Size=\"4\">"
      "<ofd:FillColor Value=\"1 0 0\"/>"
      "<ofd:TextCode>d</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{4});
  // Each hex component is one 8-bit channel: #ee, #20 and #25 are 238, 32 and 37 of 255.
  const GlyphRunItem* red = run_at(list, 0);
  REQUIRE(red != nullptr);
  CHECK_EQ(red->color_bgra, 0xFFEE2025u);

  const GlyphRunItem* black = run_at(list, 1);
  REQUIRE(black != nullptr);
  CHECK_EQ(black->color_bgra, 0xFF000000u);

  // The whole-colour hex forms and decimal lists still read as they did.
  const GlyphRunItem* whole = run_at(list, 2);
  REQUIRE(whole != nullptr);
  CHECK_EQ(whole->color_bgra, 0xFFFF0000u);

  const GlyphRunItem* decimal = run_at(list, 3);
  REQUIRE(decimal != nullptr);
  CHECK_EQ(decimal->color_bgra, 0xFFFF0000u);
}

// A colour a real document writes in 8-bit channels, not 0..1 fractions: the components scale by
// the colour space's own 255, an out-of-range component clamps, and an all-fraction list keeps the
// reading the synthetic fixtures use.
TEST(resolution_scales_eight_bit_colour_components) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      // The brown a real e-invoice sets its template in.
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\">"
      "<ofd:FillColor Value=\"156 82 35\" ColorSpace=\"5\"/>"
      "</ofd:PathObject>"
      // A component above 255 is clamped to the top of the channel.
      "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 1 1\" Fill=\"true\">"
      "<ofd:FillColor Value=\"300 -5 128\" ColorSpace=\"5\"/>"
      "</ofd:PathObject>"
      // All components within 0..1 keep the fractional reading the synthetic fixtures use.
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\" Fill=\"true\">"
      "<ofd:FillColor Value=\"1 0.5 0\" ColorSpace=\"5\"/>"
      "</ofd:PathObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{3});

  const PathItem* brown = path_at(list, 0);
  REQUIRE(brown != nullptr);
  REQUIRE(brown->fill.has_value());
  CHECK_EQ(*brown->fill, 0xFF9C5223u);

  const PathItem* clamped = path_at(list, 1);
  REQUIRE(clamped != nullptr);
  REQUIRE(clamped->fill.has_value());
  CHECK_EQ(*clamped->fill, 0xFFFF0080u);

  const PathItem* fractional = path_at(list, 2);
  REQUIRE(fractional != nullptr);
  REQUIRE(fractional->fill.has_value());
  // A 0.5 channel is 128 of 255, rounded the way the packing rounds it.
  CHECK_EQ(*fractional->fill, 0xFFFF8000u);
}

// OFD writes a gray colour as one component, the way its ColorSpace says; reading it as an RGB
// triple would leave the three channels at 0 and paint opaque black instead.
TEST(resolution_reads_a_one_component_colour_as_gray) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\" FillColor=\"0.5\"/>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"4\" FillColor=\"0.25\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">gray</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{2});

  // Half gray repeats on all three channels: 128 of 255.
  const PathItem* path = path_at(list, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->fill.has_value());
  CHECK_EQ(*path->fill, 0xFF808080u);

  // A quarter gray is 64 of 255.
  const GlyphRunItem* text = run_at(list, 1);
  REQUIRE(text != nullptr);
  CHECK_EQ(text->color_bgra, 0xFF404040u);
}

// A real document writes a paint as a child element with its ColorSpace reference, and `Color` is
// the other spelling some generators use for text. `Fill="false"` switches the element form off
// just as it does the attribute form.
TEST(resolution_reads_colour_child_elements) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      // A real document writes a paint as a child element with its ColorSpace reference.
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\">"
      "<ofd:FillColor Value=\"0.1 0.2 0.3\" ColorSpace=\"7\"/>"
      "<ofd:StrokeColor Value=\"0 1 0\" ColorSpace=\"7\"/>"
      "</ofd:PathObject>"
      // Fill="false" switches the element form off just as it does the attribute form.
      "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 1 1\" Fill=\"false\">"
      "<ofd:FillColor Value=\"0.5 0.5 0.5\"/>"
      "</ofd:PathObject>"
      "<ofd:TextObject ID=\"3\" Font=\"2\" Size=\"4\">"
      "<ofd:FillColor Value=\"0.25\" ColorSpace=\"5\"/>"
      "<ofd:TextCode X=\"0\" Y=\"0\">gray</ofd:TextCode>"
      "</ofd:TextObject>"
      // `Color` is the other spelling some generators use for text.
      "<ofd:TextObject ID=\"4\" Font=\"2\" Size=\"4\">"
      "<ofd:Color Value=\"0.5 0.5 0.5\"/>"
      "<ofd:TextCode X=\"0\" Y=\"0\">gray</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{4});

  // 0.1, 0.2 and 0.3 of a channel are 26, 51 and 77 of 255 once packed.
  const PathItem* painted = path_at(list, 0);
  REQUIRE(painted != nullptr);
  REQUIRE(painted->fill.has_value());
  CHECK_EQ(*painted->fill, 0xFF1A334Du);
  REQUIRE(painted->stroke.has_value());
  CHECK_EQ(*painted->stroke, 0xFF00FF00u);

  const PathItem* not_filled = path_at(list, 1);
  REQUIRE(not_filled != nullptr);
  CHECK(!not_filled->fill.has_value());

  // One component is gray: a quarter is 64 of 255.
  const GlyphRunItem* fill_element = run_at(list, 2);
  REQUIRE(fill_element != nullptr);
  CHECK_EQ(fill_element->color_bgra, 0xFF404040u);

  // Three equal components are the same gray reached through the RGB model.
  const GlyphRunItem* color_element = run_at(list, 3);
  REQUIRE(color_element != nullptr);
  CHECK_EQ(color_element->color_bgra, 0xFF808080u);
}

// 表 25-27: Index selects a palette entry of the ColorSpace the colour names.
TEST(resolution_paints_the_palette_colour_a_colour_space_declares) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\">"
      "<ofd:Palette><ofd:CV>0 0 0</ofd:CV><ofd:CV>255 0 0</ofd:CV></ofd:Palette>"
      "</ofd:ColorSpace></ofd:ColorSpaces>");

  const DisplayList list = layout_written(
      "<ofd:Layer><ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\">"
      "<ofd:FillColor Index=\"1\" ColorSpace=\"5\"/></ofd:PathObject></ofd:Layer>",
      resources);

  REQUIRE(list.items.size() == std::size_t{1});
  const PathItem* path = path_at(list, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->fill.has_value());
  CHECK_EQ(*path->fill, 0xFFFF0000u);
}

// An entry the document wrote and the reader could not parse is the black the fallback paints, and
// it keeps its position so every later index still selects its own colour.
TEST(resolution_palette_index_survives_an_unreadable_entry) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\"><ofd:Palette>"
      "<ofd:CV>garbage</ofd:CV><ofd:CV>255 0 0</ofd:CV>"
      "</ofd:Palette></ofd:ColorSpace></ofd:ColorSpaces>");

  const DisplayList list = layout_written(
      "<ofd:Layer><ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\">"
      "<ofd:FillColor Index=\"1\" ColorSpace=\"5\"/></ofd:PathObject></ofd:Layer>",
      resources);

  REQUIRE(list.items.size() == std::size_t{1});
  const PathItem* path = path_at(list, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->fill.has_value());
  CHECK_EQ(*path->fill, 0xFFFF0000u);
}

// A palette entry the generator wrote in hex is 8-bit by construction, and reads as the colour it
// spells rather than as a 0..1 fraction of an unreadable maximum.
TEST(resolution_paints_a_hex_palette_entry_as_the_generator_wrote_it) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\"><ofd:Palette>"
      "<ofd:CV>#ee #20 #25</ofd:CV>"
      "</ofd:Palette></ofd:ColorSpace></ofd:ColorSpaces>");

  const DisplayList list = layout_written(
      "<ofd:Layer><ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\">"
      "<ofd:FillColor Index=\"0\" ColorSpace=\"5\"/></ofd:PathObject></ofd:Layer>",
      resources);

  REQUIRE(list.items.size() == std::size_t{1});
  const PathItem* path = path_at(list, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->fill.has_value());
  CHECK_EQ(*path->fill, 0xFFEE2025u);
}

// CT_Color's `AxialShd`: a linear ramp in the object's own frame, placed on the page by the
// object's Boundary. The first stop is also the paint's solid fallback, so a renderer that cannot
// draw the ramp still paints the object.
TEST(resolution_parses_an_axial_gradient) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"4\">"
      "<ofd:FillColor><ofd:AxialShd Extend=\"3\" StartPoint=\"1 2\" EndPoint=\"30 40\">"
      "<ofd:Segment Position=\"0\"><ofd:Color Value=\"100 192 171\"/></ofd:Segment>"
      "<ofd:Segment Position=\"1\"><ofd:Color Value=\"0 140 207\"/></ofd:Segment>"
      "</ofd:AxialShd></ofd:FillColor>"
      "<ofd:TextCode>ab</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  const GradientItem* ramp = gradient_at(list, run->gradient);
  REQUIRE(ramp != nullptr);
  CHECK(ramp->kind == GradientItem::Kind::Axial);
  // The ramp is written in the object's own millimetres, and this object has no Boundary, so the
  // page DIP the item carries is the ramp as it was written.
  CHECK_EQ(ramp->x0, ofd::mm_to_dip(1.0f));
  CHECK_EQ(ramp->y0, ofd::mm_to_dip(2.0f));
  CHECK_EQ(ramp->x1, ofd::mm_to_dip(30.0f));
  CHECK_EQ(ramp->y1, ofd::mm_to_dip(40.0f));
  CHECK_EQ(ramp->extend, 3);
  REQUIRE(ramp->stops.size() == std::size_t{2});
  CHECK_EQ(ramp->stops[0].position, 0.0f);
  // The colours are 8-bit components, as the invoice writes them.
  CHECK_EQ(ramp->stops[0].bgra, 0xFF64C0ABu);
  CHECK_EQ(ramp->stops[1].bgra, 0xFF008CCFu);
  // The fallback colour is the first stop's.
  CHECK_EQ(run->color_bgra, 0xFF64C0ABu);
}

TEST(resolution_parses_a_radial_gradient) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\" Data=\"M 0 0 L 1 1\">"
      "<ofd:FillColor><ofd:RadialShd Extend=\"2\" StartPoint=\"5 5\" EndPoint=\"5 5\" "
      "EndRadius=\"7\">"
      "<ofd:Segment Position=\"0\"><ofd:Color Value=\"247 197 150\"/></ofd:Segment>"
      "<ofd:Segment Position=\"1\"><ofd:Color Value=\"231 31 24\"/></ofd:Segment>"
      "</ofd:RadialShd></ofd:FillColor>"
      "</ofd:PathObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{1});
  const PathItem* path = path_at(list, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->fill.has_value());
  const GradientItem* ramp = gradient_at(list, path->fill_gradient);
  REQUIRE(ramp != nullptr);
  CHECK(ramp->kind == GradientItem::Kind::Radial);
  // No `StartRadius` written: the ramp is concentric from nothing out to the 7 mm it names.
  CHECK_EQ(ramp->r0, 0.0f);
  CHECK_EQ(ramp->r1, ofd::mm_to_dip(7.0f));
  CHECK_EQ(ramp->extend, 2);
  REQUIRE(ramp->stops.size() == std::size_t{2});
}

// 8.3.4.2: two stops with no Position are 0 and 1.0; three are 0, 0.5, 1.0; a written position
// stays where it was written.
TEST(resolution_distributes_gradient_stops_that_have_no_position) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\"><ofd:FillColor>"
      "<ofd:AxialShd StartPoint=\"0 0\" EndPoint=\"10 0\">"
      "<ofd:Segment><ofd:Color Value=\"255 0 0\"/></ofd:Segment>"
      "<ofd:Segment><ofd:Color Value=\"0 0 255\"/></ofd:Segment></ofd:AxialShd>"
      "</ofd:FillColor></ofd:PathObject>"
      "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 1 1\" Fill=\"true\"><ofd:FillColor>"
      "<ofd:AxialShd StartPoint=\"0 0\" EndPoint=\"10 0\">"
      "<ofd:Segment><ofd:Color Value=\"255 0 0\"/></ofd:Segment>"
      "<ofd:Segment Position=\"0.2\"><ofd:Color Value=\"0 255 0\"/></ofd:Segment>"
      "<ofd:Segment><ofd:Color Value=\"0 0 255\"/></ofd:Segment></ofd:AxialShd>"
      "</ofd:FillColor></ofd:PathObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{2});

  const PathItem* two = path_at(list, 0);
  REQUIRE(two != nullptr);
  REQUIRE(two->fill.has_value());
  const GradientItem* two_stops = gradient_at(list, two->fill_gradient);
  REQUIRE(two_stops != nullptr);
  REQUIRE(two_stops->stops.size() == std::size_t{2});
  CHECK_EQ(two_stops->stops[0].position, 0.0f);
  CHECK_EQ(two_stops->stops[1].position, 1.0f);

  const PathItem* mid = path_at(list, 1);
  REQUIRE(mid != nullptr);
  REQUIRE(mid->fill.has_value());
  const GradientItem* mid_stops = gradient_at(list, mid->fill_gradient);
  REQUIRE(mid_stops != nullptr);
  REQUIRE(mid_stops->stops.size() == std::size_t{3});
  CHECK_EQ(mid_stops->stops[1].position, 0.2f);
  CHECK_EQ(mid_stops->stops[2].position, 1.0f);
}

// A gradient this build cannot draw -- a Gouraud mesh, say -- leaves the paint as the plain colour
// the element does not have: the object is dropped from the fill rather than painted with a ramp
// nobody asked for. A gradient with one usable stop is the same case.
TEST(resolution_drops_a_gradient_it_cannot_read) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\" Data=\"M 0 0 L 1 1\">"
      "<ofd:FillColor><ofd:AxialShd StartPoint=\"0 0\" EndPoint=\"1 1\">"
      "<ofd:Segment Position=\"0\"><ofd:Color Value=\"1 2 3\"/></ofd:Segment>"
      "</ofd:AxialShd></ofd:FillColor>"
      "</ofd:PathObject>"
      "<ofd:PathObject ID=\"2\" Fill=\"true\" Data=\"M 0 0 L 1 1\">"
      "<ofd:FillColor><ofd:AxialShd StartPoint=\"not-a-point\" EndPoint=\"1 1\">"
      "<ofd:Segment Position=\"0\"><ofd:Color Value=\"1 2 3\"/></ofd:Segment>"
      "<ofd:Segment Position=\"1\"><ofd:Color Value=\"4 5 6\"/></ofd:Segment>"
      "</ofd:AxialShd></ofd:FillColor>"
      "</ofd:PathObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{2});
  // No ramp reached the list: neither object asked for one this build could draw.
  CHECK(list.gradients.empty());

  const PathItem* one_stop = path_at(list, 0);
  REQUIRE(one_stop != nullptr);
  CHECK(!one_stop->fill.has_value());

  const PathItem* bad_point = path_at(list, 1);
  REQUIRE(bad_point != nullptr);
  CHECK(!bad_point->fill.has_value());
}

// The schema puts the fill rule on the path as `Rule`, with `NonZero` as the default and `Even-Odd`
// the other value. A document that asks for even-odd and is filled nonzero has its holes filled in.
TEST(resolution_reads_the_even_odd_fill_rule) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Rule=\"Even-Odd\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"2\" Rule=\"NonZero\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\"/>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{3});

  const PathItem* even_odd = path_at(list, 0);
  REQUIRE(even_odd != nullptr);
  CHECK(even_odd->even_odd);

  const PathItem* non_zero = path_at(list, 1);
  REQUIRE(non_zero != nullptr);
  CHECK(!non_zero->even_odd);

  const PathItem* absent = path_at(list, 2);
  REQUIRE(absent != nullptr);
  CHECK(!absent->even_odd);
}
