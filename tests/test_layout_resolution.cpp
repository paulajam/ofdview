// The text-decoding side of the layout pass: what a document's spelling -- a TextCode's X/Y and
// advances, 表 45's escapes, 表 46's defaults, 表 47's directions, 表 48's glyph lists -- resolves
// to on the run the page draws. A test that is about the spelling keeps the XML; one that is about
// a resolved value builds the structs.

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
#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"
#include "ofd/xml.hpp"
#include "ofd_fixture.hpp"
#include "schema_objects.hpp"
#include "test_framework.hpp"

using ofd::DisplayList;
using ofd::GlyphRunItem;
using ofd::LayoutInput;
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
