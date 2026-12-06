// The resolution side of the layout pass: what a document's spelling resolves to on the items the
// page draws -- a TextCode's X/Y and advances, 表 45's escapes, 表 46's defaults, 表 47's
// directions and 表 48's glyph lists on the run; 表 34's pen, 表 26/27's colours and the ramps a
// gradient colour carries on the path and the run alike; 8.4's clip areas, a Boundary's placement
// and 表 43's images on the clip and image items; the page size 表 12 takes from the page's own
// `Area`, its templates or Document.xml, and the content a composite reaches through 表 49's
// `CompositeGraphicUnit`. A test that is about the spelling keeps the XML; one that is about a
// resolved value builds the structs.

#include <algorithm>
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
#include "ofd/layout_internal.hpp"
#include "ofd/resources.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"
#include "ofd/xml.hpp"
#include "layout_helpers.hpp"
#include "ofd_fixture.hpp"
#include "schema_objects.hpp"
#include "test_framework.hpp"

using ofd::ClipItem;
using ofd::DisplayList;
using ofd::GlyphRunItem;
using ofd::GradientItem;
using ofd::ImageItem;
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
  return test::without_page_clip(ofd::layout_page(in));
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
  return test::without_page_clip(ofd::layout_page(in));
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
  return test::without_page_clip(ofd::layout_page(in));
}

// `text` parsed as a whole `ofd:Page` document and kept in `doc`. A test about the page element
// itself -- its own `Area`, its `Template` references -- writes the document; the `layout_written`
// fixture wraps only the `ofd:Content` children of one.
pugi::xml_node page_root_written(pugi::xml_document& doc, std::string_view text) {
  REQUIRE(ofd::xml::load(doc, ofd::test::as_bytes(text), nullptr));
  return ofd::xml::child(doc, ofd::xml::kOfdNs, "Page");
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

// The kind of item a page's list holds: a unit of ink, or the pair a clip brackets it with.
using Item = decltype(DisplayList::items)::value_type;

// Whether an item paints. A clip push and its pop bracket a unit and place it; they are not ink
// themselves, so the lookups below count what paints and leave the brackets where they are.
bool draws_something(const Item& item) {
  return !std::holds_alternative<ClipItem>(item) &&
         !std::holds_alternative<ofd::ClipPopItem>(item);
}

// How many items of `list` paint.
std::size_t drawn_count(const DisplayList& list) {
  return static_cast<std::size_t>(
      std::count_if(list.items.begin(), list.items.end(), draws_something));
}

// The `index`-th item of `list` that paints, or nullptr.
const Item* drawn_at(const DisplayList& list, std::size_t index) {
  std::size_t seen = 0;
  for (const Item& item : list.items) {
    if (!draws_something(item)) {
      continue;
    }
    if (seen == index) {
      return &item;
    }
    ++seen;
  }
  return nullptr;
}

// The `index`-th glyph run of a list, or nullptr so a REQUIRE at the call site reports a layout
// that produced something else.
const GlyphRunItem* run_at(const DisplayList& list, std::size_t index) {
  const Item* item = drawn_at(list, index);
  return item == nullptr ? nullptr : std::get_if<GlyphRunItem>(item);
}

// The single glyph run a page of one run produces.
const GlyphRunItem* only_run(const DisplayList& list) {
  if (drawn_count(list) != std::size_t{1}) {
    return nullptr;
  }
  return run_at(list, 0);
}

// The `index`-th path of a list, or nullptr -- the same bounds-checked lookup `run_at` gives a run.
const PathItem* path_at(const DisplayList& list, std::size_t index) {
  const Item* item = drawn_at(list, index);
  return item == nullptr ? nullptr : std::get_if<PathItem>(item);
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

// The `index`-th clip push of a list, or nullptr -- the same bounds-checked lookup `path_at` gives an
// item of another kind.
const ClipItem* clip_at(const DisplayList& list, std::size_t index) {
  if (index >= list.items.size()) {
    return nullptr;
  }
  return std::get_if<ClipItem>(&list.items[index]);
}

// Whether the item at `index` is the pop that closes the clip push before it.
bool clip_pop_at(const DisplayList& list, std::size_t index) {
  return index < list.items.size() && std::holds_alternative<ofd::ClipPopItem>(list.items[index]);
}

// The `index`-th image of a list, or nullptr.
const ImageItem* image_at(const DisplayList& list, std::size_t index) {
  const Item* item = drawn_at(list, index);
  return item == nullptr ? nullptr : std::get_if<ImageItem>(item);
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
  // 表 46 gives `DeltaX` no default: four characters, four written advances, none of them
  // written here.
  REQUIRE(bare->advances_dip.size() == std::size_t{4});
  CHECK_EQ(bare->advances_dip[0], 0.0f);
  CHECK_EQ(bare->advances_dip[3], 0.0f);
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
  REQUIRE(broken->advances_dip.size() == std::size_t{3});
  CHECK_EQ(broken->advances_dip[1], 0.0f);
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
  // One written advance for three characters: 表 46 says every character takes it.
  REQUIRE(first->advances_dip.size() == std::size_t{3});
  CHECK_EQ(first->advances_dip[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(first->advances_dip[1], ofd::mm_to_dip(2.0f));
  CHECK_EQ(first->advances_dip[2], ofd::mm_to_dip(2.0f));

  CHECK_EQ(second->utf8, std::string("two"));
  CHECK_EQ(second->origin_x, ofd::mm_to_dip(9.0f));
  CHECK_EQ(second->origin_y, ofd::mm_to_dip(15.0f));
  REQUIRE(second->advances_dip.size() == std::size_t{3});
  CHECK_EQ(second->advances_dip[0], ofd::mm_to_dip(3.0f));
  CHECK_EQ(second->advances_dip[1], ofd::mm_to_dip(4.0f));
  CHECK_EQ(second->advances_dip[2], ofd::mm_to_dip(4.0f));

  // The second object keeps its own single code: codes never leak across objects.
  CHECK_EQ(third->utf8, std::string("three"));
  CHECK_EQ(third->origin_x, ofd::mm_to_dip(7.0f));
  REQUIRE(third->advances_dip.size() == std::size_t{5});
  CHECK_EQ(third->advances_dip[0], 0.0f);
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
    REQUIRE(broken->advances_dip.size() == std::size_t{2});
    CHECK_EQ(broken->advances_dip[0], 0.0f);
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

// 表 47: 阅读方向 is 0/90/180/270 -- 90 竖排向下, 180 从右往左, 270 从下往上. It orders the deltas a
// document writes; a code that writes none has no step to apply, so every character sits on the
// code's own origin and nothing is stepped in from the size. `CharDirection` is not an offset but
// a turn, so it still applies: each character is laid on its side where it stands.
TEST(resolution_parses_read_and_char_direction) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"3.6\" ReadDirection=\"90\">"
      "<ofd:TextCode X=\"0\" Y=\"3.1\">竖排文字</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"3.6\" ReadDirection=\"90\" "
      "CharDirection=\"90\">"
      "<ofd:TextCode X=\"0\" Y=\"3.1\">竖排文字</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"3\" Font=\"10\" Size=\"3.6\" ReadDirection=\"180\">"
      "<ofd:TextCode X=\"30\" Y=\"3.1\">向右往左</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"4\" Font=\"10\" Size=\"3.6\" ReadDirection=\"270\">"
      "<ofd:TextCode X=\"0\" Y=\"30\">自下而上</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"5\" Font=\"10\" Size=\"3.6\">"
      "<ofd:TextCode X=\"0\" Y=\"3.1\">横向文字</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  // Four upright runs of four characters, and four more of one character each for the turned
  // object: eight items, none of them carrying a row or an advance the document did not write.
  REQUIRE(list.items.size() == std::size_t{8});

  const GlyphRunItem* degrees = run_at(list, 0);
  REQUIRE(degrees != nullptr);
  CHECK_EQ(degrees->utf8, std::string("竖排文字"));
  CHECK(!degrees->sideways);
  CHECK_EQ(degrees->turn, 0);
  CHECK(degrees->offsets_y_dip.empty());
  REQUIRE(degrees->advances_dip.size() == std::size_t{4});
  CHECK(degrees->advances_are_absolute);
  for (const float advance : degrees->advances_dip) {
    CHECK_EQ(advance, 0.0f);
  }

  // CharDirection 90 lays each character on its side, where its code put it: with no `DeltaY` the
  // four characters share one origin rather than a row apiece.
  for (std::size_t index = 1; index < 5; ++index) {
    const GlyphRunItem* sideways = run_at(list, index);
    REQUIRE(sideways != nullptr);
    CHECK(sideways->sideways);
    CHECK(sideways->offsets_y_dip.empty());
    CHECK(near(sideways->origin_x, ofd::mm_to_dip(0.0f)));
    CHECK(near(sideways->origin_y, ofd::mm_to_dip(3.1f)));
  }

  // 180 reads right to left, but it does not turn the document's `DeltaX` around: with none
  // written, the pen stands still.
  const GlyphRunItem* right_to_left = run_at(list, 5);
  REQUIRE(right_to_left != nullptr);
  REQUIRE(right_to_left->advances_dip.size() == std::size_t{4});
  for (const float advance : right_to_left->advances_dip) {
    CHECK_EQ(advance, 0.0f);
  }
  CHECK(!right_to_left->sideways);
  CHECK_EQ(right_to_left->origin_x, ofd::mm_to_dip(30.0f));

  // 270 is a column read upwards: again, the rows are the ones the document writes.
  const GlyphRunItem* bottom_to_top = run_at(list, 6);
  REQUIRE(bottom_to_top != nullptr);
  CHECK(bottom_to_top->offsets_y_dip.empty());
  REQUIRE(bottom_to_top->advances_dip.size() == std::size_t{4});
  CHECK_EQ(bottom_to_top->advances_dip[0], 0.0f);
  CHECK(!bottom_to_top->sideways);
  CHECK_EQ(bottom_to_top->origin_y, ofd::mm_to_dip(30.0f));

  // Neither direction: horizontal text with no deltas, and therefore no advance either.
  const GlyphRunItem* horizontal = run_at(list, 7);
  REQUIRE(horizontal != nullptr);
  CHECK_EQ(horizontal->utf8, std::string("横向文字"));
  CHECK(!horizontal->sideways);
  CHECK_EQ(horizontal->turn, 0);
  REQUIRE(horizontal->advances_dip.size() == std::size_t{4});
  CHECK_EQ(horizontal->advances_dip[3], 0.0f);
  CHECK(horizontal->offsets_y_dip.empty());
}

// 表 46 gives `DeltaX`/`DeltaY` no default: a character the document wrote no advance for does
// not move the pen, and one it wrote no row for stays on the code's own baseline. Nothing is filled
// in from the face's metrics or from the object's `Size` -- the run carries an explicit advance for
// every character, and the ones the document left out are zero.
TEST(resolution_text_without_deltas_makes_no_offsets) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"3.6\">"
      "<ofd:TextCode X=\"0\" Y=\"3.1\">abc</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"3.6\" ReadDirection=\"90\">"
      "<ofd:TextCode X=\"0\" Y=\"3.1\">abc</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"3\" Font=\"10\" Size=\"3.6\" ReadDirection=\"180\">"
      "<ofd:TextCode X=\"30\" Y=\"3.1\">abc</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{3});
  for (std::size_t index = 0; index < 3; ++index) {
    const GlyphRunItem* run = run_at(list, index);
    REQUIRE(run != nullptr);
    REQUIRE(run->advances_dip.size() == std::size_t{3});
    CHECK_EQ(run->advances_dip[0], 0.0f);
    CHECK_EQ(run->advances_dip[1], 0.0f);
    CHECK_EQ(run->advances_dip[2], 0.0f);
    CHECK(run->offsets_y_dip.empty());
  }
}

// What the document does write is used as written: a `ReadDirection` does not negate a `DeltaX`,
// a `DeltaY` list is the per-character row step, and a list shorter than the text leaves the
// characters after it where they are.
TEST(resolution_written_deltas_are_used_as_written) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      // Right-to-left text whose own DeltaX walks rightwards: the document's numbers stand.
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"3.6\" ReadDirection=\"180\">"
      "<ofd:TextCode X=\"0\" Y=\"3.1\" DeltaX=\"2 1\">ab</ofd:TextCode></ofd:TextObject>"
      // A column: its rows are the DeltaY the document wrote, four millimetres apart.
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"3.6\" ReadDirection=\"90\">"
      "<ofd:TextCode X=\"0\" Y=\"0\" DeltaY=\"4 4\">abc</ofd:TextCode></ofd:TextObject>"
      // A short DeltaX that is not one value: the last written value carries on.
      "<ofd:TextObject ID=\"3\" Font=\"10\" Size=\"3.6\">"
      "<ofd:TextCode X=\"0\" Y=\"3.1\" DeltaX=\"2 1\">abc</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{3});

  const GlyphRunItem* right_to_left = run_at(list, 0);
  REQUIRE(right_to_left != nullptr);
  REQUIRE(right_to_left->advances_dip.size() == std::size_t{2});
  CHECK_EQ(right_to_left->advances_dip[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(right_to_left->advances_dip[1], ofd::mm_to_dip(1.0f));

  const GlyphRunItem* column = run_at(list, 1);
  REQUIRE(column != nullptr);
  REQUIRE(column->offsets_y_dip.size() == std::size_t{3});
  CHECK_EQ(column->offsets_y_dip[0], 0.0f);
  CHECK_EQ(column->offsets_y_dip[1], ofd::mm_to_dip(4.0f));
  CHECK_EQ(column->offsets_y_dip[2], ofd::mm_to_dip(8.0f));
  REQUIRE(column->advances_dip.size() == std::size_t{3});
  CHECK_EQ(column->advances_dip[0], 0.0f);
  CHECK_EQ(column->advances_dip[2], 0.0f);

  const GlyphRunItem* short_list = run_at(list, 2);
  REQUIRE(short_list != nullptr);
  REQUIRE(short_list->advances_dip.size() == std::size_t{3});
  CHECK_EQ(short_list->advances_dip[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(short_list->advances_dip[1], ofd::mm_to_dip(1.0f));
  CHECK_EQ(short_list->advances_dip[2], ofd::mm_to_dip(1.0f));
}

// The single-value form of 表 46, read straight from the document: `DeltaX="2"` is the advance of
// all three characters, and `DeltaY="4"` steps every row four millimetres down.
TEST(resolution_one_delta_value_applies_to_every_character) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"3.6\">"
      "<ofd:TextCode X=\"0\" Y=\"3.1\" DeltaX=\"2\">abc</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"3.6\" ReadDirection=\"90\">"
      "<ofd:TextCode X=\"0\" Y=\"0\" DeltaY=\"4\">abc</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{2});
  const GlyphRunItem* advances = run_at(list, 0);
  REQUIRE(advances != nullptr);
  REQUIRE(advances->advances_dip.size() == std::size_t{3});
  for (const float advance : advances->advances_dip) {
    CHECK_EQ(advance, ofd::mm_to_dip(2.0f));
  }
  CHECK(advances->offsets_y_dip.empty());

  const GlyphRunItem* rows = run_at(list, 1);
  REQUIRE(rows != nullptr);
  REQUIRE(rows->offsets_y_dip.size() == std::size_t{3});
  CHECK_EQ(rows->offsets_y_dip[0], 0.0f);
  CHECK_EQ(rows->offsets_y_dip[1], ofd::mm_to_dip(4.0f));
  CHECK_EQ(rows->offsets_y_dip[2], ofd::mm_to_dip(8.0f));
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

// 表 48 read the way 数科 reads it, and the way a protected document needs: a `CGTransform` that
// covers only the beginning of a code draws those characters and stops there. Such a document writes
// a decoy text layer -- scrambled, or masked with `*` -- longer than the glyphs it names, because the
// glyphs are what the page shows; the embedded font has no `cmap` at all, so indices are the only
// reading there is. The run is as long as the range, which keeps its glyphs, its advances and its
// width to the object's own Boundary.
TEST(resolution_draws_the_characters_a_transform_covers_and_stops_there) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:CGTransform CodePosition=\"0\" CodeCount=\"6\" GlyphCount=\"6\">"
      "<ofd:Glyphs>11 12 13 14 15 16</ofd:Glyphs>"
      "</ofd:CGTransform>"
      "<ofd:TextCode DeltaX=\"1 1 1 1 1\">abcdefghij</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  // The six characters the range covers, not the ten the code spells.
  CHECK_EQ(run->utf8, std::string("abcdef"));
  REQUIRE(run->advances_dip.size() == std::size_t{6});
  CHECK_EQ(run->advances_dip[0], ofd::mm_to_dip(1.0f));
  CHECK_EQ(run->advances_dip[5], ofd::mm_to_dip(1.0f));
  REQUIRE(run->glyph_ids.size() == std::size_t{6});
  CHECK_EQ(run->glyph_ids[5], std::uint16_t{16});
  CHECK(run->glyph_at.empty());
}

// A range that starts past the code's first character names nothing for the characters before it, so
// there is no length to stop at: the code is drawn as it is spelled, by the font's character map.
TEST(resolution_a_transform_that_starts_late_draws_the_whole_code) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:CGTransform CodePosition=\"2\" CodeCount=\"3\" GlyphCount=\"3\">"
      "<ofd:Glyphs>11 12 13</ofd:Glyphs>"
      "</ofd:CGTransform>"
      "<ofd:TextCode>abcdef</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK_EQ(run->utf8, std::string("abcdef"));
  CHECK(run->glyph_ids.empty());
  CHECK(run->glyph_at.empty());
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

  REQUIRE(drawn_count(list) == std::size_t{3});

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

// 表 34's `LineWidth` is the pen's own size, and a pen of no width draws nothing in either
// rasteriser: both backends already skip a stroke whose width is not positive. `Stroke` defaults to
// true, so the width is the only thing that can say "no line" -- a path with a zero or damaged
// negative pen is therefore handed no stroke at all, rather than a paint the renderer can only
// discard, and a gradient pen at zero width leaves no orphan ramp in the display list.
TEST(resolution_path_with_zero_line_width_strokes_nothing) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      // `Stroke` absent (its default is true), a zero pen: nothing is painted.
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" LineWidth=\"0\"/>"
      // A negative width is a damaged pen, not a hairline: nothing either.
      "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 2 2\" LineWidth=\"-1\"/>"
      // A gradient pen at zero width must not register its ramp.
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 3 3\" LineWidth=\"0\">"
      "<ofd:StrokeColor><ofd:AxialShd StartPoint=\"0 0\" EndPoint=\"10 0\">"
      "<ofd:Segment Position=\"0\"><ofd:Color Value=\"255 0 0\"/></ofd:Segment>"
      "<ofd:Segment Position=\"1\"><ofd:Color Value=\"0 0 255\"/></ofd:Segment>"
      "</ofd:AxialShd></ofd:StrokeColor></ofd:PathObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{3});
  for (std::size_t index = 0; index < 3; ++index) {
    const PathItem* item = path_at(list, index);
    REQUIRE(item != nullptr);
    CHECK(!item->stroke.has_value());
    CHECK(!item->fill.has_value());
    CHECK_EQ(item->stroke_gradient, -1);
  }
  CHECK(list.gradients.empty());
}

// The two switches are independent: a zero pen costs the stroke and leaves the fill alone.
TEST(resolution_zero_line_width_keeps_the_fill) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 10 0 L 10 10 L 0 10\" Fill=\"true\" "
      "FillColor=\"#FF0000\" LineWidth=\"0\"/>"
      "</ofd:Layer>");

  const PathItem* item = path_at(list, 0);
  REQUIRE(item != nullptr);
  REQUIRE(item->fill.has_value());
  CHECK_EQ(*item->fill, 0xFFFF0000u);
  CHECK(!item->stroke.has_value());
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

// 8.4: an object's `Clips` holds one or more `Clip`s, each of them one or more `Area`s, and an area
// is a path or a text object whose glyph outlines are the region. The areas of one `Clip` are one
// region: `paint_clip` pushes a single item holding every area's geometry around the object, and the
// pop closes it.
TEST(resolution_parses_object_clips) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\" Data=\"M 0 0 L 10.722 0 L 10.722 7.803 L 0 7.803\">"
      "<ofd:FillColor Value=\"0 140 207\"/>"
      "<ofd:Clips>"
      "<ofd:Clip><ofd:Area CTM=\"0.3528 0 0 0.3528 0 0\">"
      "<ofd:Path Boundary=\"0 0 10.722 7.803\" Rule=\"Even-Odd\" CTM=\"2 0 0 2 1 1\">"
      "<ofd:AbbreviatedData>M 0 7.803 L 10.722 3.902 L 0 0 C</ofd:AbbreviatedData>"
      "</ofd:Path></ofd:Area>"
      // 8.4 lets an area be a text object: its glyph outlines join the same region.
      "<ofd:Area><ofd:Text Boundary=\"0 0 1 1\" Font=\"9\" Size=\"1\">"
      "<ofd:TextCode X=\"0\" Y=\"1\">A</ofd:TextCode></ofd:Text></ofd:Area>"
      "</ofd:Clip>"
      "</ofd:Clips>"
      "</ofd:PathObject>"
      "</ofd:Layer>");

  // One clip of two areas: the push, the object, the pop.
  REQUIRE(list.items.size() == std::size_t{3});

  const ClipItem* clip = clip_at(list, 0);
  REQUIRE(clip != nullptr);
  // Two turns and a placement, each on its own step (8.1.4, 表 33, 表 34): the `Path` an area holds
  // is a unit like any other, so its own CTM turns its numbers inside the area (2x + 1 here); the
  // area's CTM then takes the area into the object's space (0.3528), which is the region's own
  // millimetres. `C` is OFD's close, so the data is a move, two lines and the close, in that order.
  const auto area_x = [](float number) { return 0.3528f * (2.0f * number + 1.0f); };
  REQUIRE(clip->segs.size() == std::size_t{4});
  CHECK(clip->segs[0].kind == ofd::PathSeg::Kind::MoveTo);
  CHECK_EQ(clip->segs[0].x[0], ofd::mm_to_dip(area_x(0.0f)));
  CHECK_EQ(clip->segs[0].x[1], ofd::mm_to_dip(area_x(7.803f)));
  CHECK(clip->segs[1].kind == ofd::PathSeg::Kind::LineTo);
  CHECK_EQ(clip->segs[1].x[0], ofd::mm_to_dip(area_x(10.722f)));
  CHECK_EQ(clip->segs[1].x[1], ofd::mm_to_dip(area_x(3.902f)));
  CHECK(clip->segs[2].kind == ofd::PathSeg::Kind::LineTo);
  CHECK_EQ(clip->segs[2].x[0], ofd::mm_to_dip(area_x(0.0f)));
  CHECK_EQ(clip->segs[2].x[1], ofd::mm_to_dip(area_x(0.0f)));
  CHECK(clip->segs[3].kind == ofd::PathSeg::Kind::Close);

  // The area written as text joins the path area's contours in the same region: the run of glyphs
  // it names, laid out where the document put it. This is a second `Area`, and it declares no CTM
  // of its own -- each area is turned by its own, so the run keeps the size the document wrote.
  REQUIRE(clip->texts.size() == std::size_t{1});
  CHECK_EQ(clip->texts[0].utf8, std::string("A"));
  CHECK_EQ(clip->texts[0].size_dip, ofd::mm_to_dip(1.0f));
  CHECK_EQ(clip->texts[0].origin_x, 0.0f);
  CHECK_EQ(clip->texts[0].origin_y, ofd::mm_to_dip(1.0f));
  // A text region is filled by glyph outlines, which no path's winding rule decides, so the region
  // fills non-zero: an even-odd area keeps its rule only when every area of the clip agrees.
  CHECK(!clip->even_odd);

  const PathItem* path = path_at(list, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->segs.size() == std::size_t{4});
  CHECK_EQ(path->segs[1].x[0], ofd::mm_to_dip(10.722f));
  CHECK_EQ(path->segs[2].x[1], ofd::mm_to_dip(7.803f));
  REQUIRE(path->fill.has_value());
  CHECK_EQ(*path->fill, 0xFF008CCFu);

  CHECK(clip_pop_at(list, 2));
}

// 8.1.4 and 表 33: the clip's data is already in the object's space, and an `Area`'s own CTM is a
// further transform of the numbers the area holds -- not one applied on top of the object's CTM,
// which belongs to the object's own content. A 数科-made deck writes a page-box worth of numbers
// under an area CTM of the same 0.3528 its objects carry; stacking the two shrank the region eight
// times over and moved it off the thing it cuts.
TEST(resolution_a_clip_area_ctm_places_the_numbers_it_holds) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" CTM=\"0.3528 0 0 0.3528 10 20\" "
      "Boundary=\"19.8 95.4 320 1.4\" Fill=\"true\" "
      "LineWidth=\"2\" Data=\"M -56.1929 -405.9685 L 1636.1703 -405.9685\">"
      "<ofd:FillColor Value=\"0 140 207\"/>"
      "<ofd:Clips><ofd:Clip>"
      "<ofd:Area CTM=\"0.3528 0 0 0.3528 0 0\">"
      "<ofd:Path Boundary=\"-56.1929 -270.3465 907.087 680.315\">"
      "<ofd:AbbreviatedData>M 0 680.315 L 907.087 680.315 L 907.087 0 L 0 0 C</ofd:AbbreviatedData>"
      "</ofd:Path></ofd:Area></ofd:Clip></ofd:Clips>"
      "</ofd:PathObject></ofd:Layer>");

  // The object's Boundary is a clip of its own, pushed before the `Clips` it declares, so the
  // region those areas make is the second push.
  const ClipItem* clip = clip_at(list, 1);
  REQUIRE(clip != nullptr);
  REQUIRE(clip->segs.size() == std::size_t{5});
  // Four steps, each the standard's: the numbers, moved by the area path's own Boundary corner, out
  // of the area's own CTM, and finally placed by the object's Boundary. The object's CTM is the
  // object's business and no part of this -- stacked in, the region landed 240 mm below the line it
  // was written to cut. What comes out is the page box, which is what the converter meant.
  const auto near = [](float a, float b) { return std::abs(a - b) < 0.05f; };
  CHECK(near(clip->segs[0].x[0], ofd::mm_to_dip(19.8f + 0.3528f * (0.0f - 56.1929f))));
  CHECK(near(clip->segs[0].x[1], ofd::mm_to_dip(95.4f + 0.3528f * (680.315f - 270.3465f))));
  CHECK(near(clip->segs[1].x[0], ofd::mm_to_dip(19.8f + 0.3528f * (907.087f - 56.1929f))));
  CHECK(near(clip->segs[2].x[1], ofd::mm_to_dip(95.4f + 0.3528f * (0.0f - 270.3465f))));
  // ...which the reader should read as the page: a hair under 0 mm from either edge.
  CHECK(std::abs(clip->segs[0].x[0]) < ofd::mm_to_dip(0.1f));
  CHECK(std::abs(clip->segs[2].x[1]) < ofd::mm_to_dip(0.1f));
  CHECK(std::abs(clip->segs[1].x[0] - ofd::mm_to_dip(320.0f)) < ofd::mm_to_dip(0.2f));
  CHECK(std::abs(clip->segs[0].x[1] - ofd::mm_to_dip(240.0f)) < ofd::mm_to_dip(0.2f));
}

// 表 35's graphic object is a unit like any other, so a `Path` an area holds may carry its own CTM,
// and 表 33 keeps that inside the area. A converter whose area numbers are the page in millimetres
// writes that CTM as the inverse of the object's scale, which only lands on the page box when the
// area's numbers are turned by it first and the object's CTM then places them.
TEST(resolution_a_clip_path_ctm_turns_the_numbers_inside_the_area) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" CTM=\"136.144 0 0 105.83334 0 0\" "
      "Boundary=\"36.91467 27.51667 136.144 105.83334\" Fill=\"true\" "
      "Data=\"M 0 0 L 1 0 L 1 1 L 0 1\">"
      "<ofd:FillColor Value=\"0 140 207\"/>"
      "<ofd:Clips><ofd:Clip>"
      "<ofd:Area>"
      "<ofd:Path CTM=\"0.00735 0 0 0.00945 0 0\" Boundary=\"0 0 136.144 105.83334\">"
      "<ofd:AbbreviatedData>M 0 0 L 0 296.92599 L 209.97333 296.92599 L 209.97333 0 C"
      "</ofd:AbbreviatedData>"
      "</ofd:Path></ofd:Area></ofd:Clip></ofd:Clips>"
      "</ofd:PathObject></ofd:Layer>");

  const ClipItem* clip = clip_at(list, 1);
  REQUIRE(clip != nullptr);
  REQUIRE(clip->segs.size() == std::size_t{5});
  // 0.00735 x 209.97333 x 136.144 is the 210 mm page width (to the bit); 0.00945 x 296.92599 x
  // 105.83334 the 297 mm of its height. The area carries no CTM of its own, so the object's is what
  // places it -- the region is the page box, which is the no-op clip the converter meant.
  const float across = 0.00735f * 209.97333f * 136.144f;
  const float down = 0.00945f * 296.92599f * 105.83334f;
  CHECK(std::abs(across - 210.0f) < 0.2f);
  CHECK(std::abs(down - 297.0f) < 0.2f);
  const auto near = [](float a, float b) { return std::abs(a - b) < 0.05f; };
  CHECK(near(clip->segs[0].x[0], ofd::mm_to_dip(36.91467f)));
  CHECK(near(clip->segs[0].x[1], ofd::mm_to_dip(27.51667f)));
  CHECK(near(clip->segs[2].x[0], ofd::mm_to_dip(36.91467f + across)));
  CHECK(near(clip->segs[2].x[1], ofd::mm_to_dip(27.51667f + down)));
}

// 8.4: the areas of one `Clip` are one region. Two path areas therefore reach the list as one
// `ClipItem` carrying both contours, not as two nested clips -- which the renderers would combine by
// intersection, and two areas that do not overlap would then clip the object away entirely.
TEST(resolution_a_clip_with_two_areas_is_one_region) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\" Data=\"M 0 0 L 20 0 L 20 10 L 0 10\">"
      "<ofd:FillColor Value=\"0 140 207\"/>"
      "<ofd:Clips><ofd:Clip>"
      "<ofd:Area><ofd:Path Boundary=\"0 0 10 10\" Rule=\"Even-Odd\">"
      "<ofd:AbbreviatedData>M 2 2 L 8 2 L 8 8 L 2 8 C</ofd:AbbreviatedData>"
      "</ofd:Path></ofd:Area>"
      // The second area's corner is (10, 0), so its own numbers count from there: written as the
      // 2..8 square that lands at 12..18 in the object's space (8.1.4).
      "<ofd:Area><ofd:Path Boundary=\"10 0 10 10\">"
      "<ofd:AbbreviatedData>M 2 2 L 8 2 L 8 8 L 2 8 C</ofd:AbbreviatedData>"
      "</ofd:Path></ofd:Area>"
      "</ofd:Clip></ofd:Clips>"
      "</ofd:PathObject>"
      "</ofd:Layer>");

  // One clip of two areas: the push, the object, the pop.
  REQUIRE(list.items.size() == std::size_t{3});
  const ClipItem* clip = clip_at(list, 0);
  REQUIRE(clip != nullptr);
  // Both areas' contours are in the one item: the first area's move, three lines and close, then
  // the second area's.
  REQUIRE(clip->segs.size() == std::size_t{10});
  CHECK(clip->segs[0].kind == ofd::PathSeg::Kind::MoveTo);
  CHECK_EQ(clip->segs[0].x[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(clip->segs[0].x[1], ofd::mm_to_dip(2.0f));
  CHECK(clip->segs[5].kind == ofd::PathSeg::Kind::MoveTo);
  CHECK_EQ(clip->segs[5].x[0], ofd::mm_to_dip(12.0f));
  CHECK_EQ(clip->segs[5].x[1], ofd::mm_to_dip(2.0f));
  CHECK(clip->segs[9].kind == ofd::PathSeg::Kind::Close);
  CHECK(clip->texts.empty());
  // The first area asks for even-odd and the second does not, so the region fills non-zero: an area
  // keeps `Rule="Even-Odd"` only when every area of the clip agrees.
  CHECK(!clip->even_odd);
  CHECK(path_at(list, 0) != nullptr);
  CHECK(clip_pop_at(list, 2));
}

// The same clip written the way GB/T 33190 writes it, and the way the documents in the wild carry
// it: the area holds a `PathObject`, not a bare `Path`. Reading only `Path` left every such clip
// unrecognised, so the object painted whole -- a timeline marker that should have been cut to a
// circle came out a square, and a seal's paper covered the page it was stamped on.
TEST(resolution_parses_object_clips_written_as_path_objects) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\">"
      "<ofd:FillColor Value=\"0 140 207\"/>"
      "<ofd:AbbreviatedData>M 0 0 L 10 0 L 10 10 L 0 10 C</ofd:AbbreviatedData>"
      "<ofd:Clips><ofd:Clip><ofd:Area>"
      "<ofd:PathObject ID=\"2\" Boundary=\"0 0 80 34\" LineWidth=\"0\">"
      "<ofd:AbbreviatedData>M 40 3 B 51.8 3 61.6 10.5 61.6 17 C</ofd:AbbreviatedData>"
      "</ofd:PathObject></ofd:Area></ofd:Clip></ofd:Clips>"
      "</ofd:PathObject></ofd:Layer>");

  // One area: the push, the object, the pop.
  REQUIRE(list.items.size() == std::size_t{3});

  const ClipItem* area = clip_at(list, 0);
  REQUIRE(area != nullptr);
  // `B` is the cubic -- two control points and the end point -- and `C` is OFD's close.
  REQUIRE(area->segs.size() == std::size_t{3});
  CHECK(area->segs[0].kind == ofd::PathSeg::Kind::MoveTo);
  CHECK_EQ(area->segs[0].x[0], ofd::mm_to_dip(40.0f));
  CHECK_EQ(area->segs[0].x[1], ofd::mm_to_dip(3.0f));
  CHECK(area->segs[1].kind == ofd::PathSeg::Kind::CubicTo);
  CHECK_EQ(area->segs[1].x[0], ofd::mm_to_dip(51.8f));
  CHECK_EQ(area->segs[1].x[1], ofd::mm_to_dip(3.0f));
  CHECK_EQ(area->segs[1].x[2], ofd::mm_to_dip(61.6f));
  CHECK_EQ(area->segs[1].x[3], ofd::mm_to_dip(10.5f));
  CHECK_EQ(area->segs[1].x[4], ofd::mm_to_dip(61.6f));
  CHECK_EQ(area->segs[1].x[5], ofd::mm_to_dip(17.0f));
  CHECK(area->segs[2].kind == ofd::PathSeg::Kind::Close);
  CHECK(area->texts.empty());
  // The one area writes no `Rule`, so it fills by the non-zero winding rule.
  CHECK(!area->even_odd);

  REQUIRE(path_at(list, 0) != nullptr);
  CHECK(clip_pop_at(list, 2));
}

// A `Clip`'s areas are graphic units too: one the document marks `Visible="false"` cuts nothing,
// and the region is the union of the areas that are visible. The invisible path below writes a
// square the visible one does not, so a region that still carries it has ten contours and starts at
// (2, 2) instead of (12, 2).
TEST(resolution_an_invisible_clip_area_does_not_clip) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\" Data=\"M 0 0 L 20 0 L 20 10 L 0 10\">"
      "<ofd:FillColor Value=\"0 140 207\"/>"
      "<ofd:Clips><ofd:Clip>"
      "<ofd:Area><ofd:Path Visible=\"false\" Boundary=\"0 0 10 10\">"
      "<ofd:AbbreviatedData>M 2 2 L 8 2 L 8 8 L 2 8 C</ofd:AbbreviatedData>"
      "</ofd:Path></ofd:Area>"
      // The second area's corner is (10, 0), so its own numbers count from there: written as the
      // 2..8 square that lands at 12..18 in the object's space (8.1.4).
      "<ofd:Area><ofd:Path Boundary=\"10 0 10 10\">"
      "<ofd:AbbreviatedData>M 2 2 L 8 2 L 8 8 L 2 8 C</ofd:AbbreviatedData>"
      "</ofd:Path></ofd:Area>"
      "</ofd:Clip></ofd:Clips></ofd:PathObject>"
      "</ofd:Layer>");

  // One clip, one region: the push, the object, the pop.
  REQUIRE(list.items.size() == std::size_t{3});
  const ClipItem* clip = clip_at(list, 0);
  REQUIRE(clip != nullptr);
  // Only the visible area's move, three lines and close.
  REQUIRE(clip->segs.size() == std::size_t{5});
  CHECK_EQ(clip->segs[0].x[0], ofd::mm_to_dip(12.0f));
  CHECK_EQ(clip->segs[0].x[1], ofd::mm_to_dip(2.0f));
  CHECK_EQ(clip->segs[4].kind, ofd::PathSeg::Kind::Close);
  CHECK(path_at(list, 0) != nullptr);
  CHECK(clip_pop_at(list, 2));
}

// Review Focus 2: a clip area written as a text object is laid out with the raw `Size` the document
// wrote, not with the 3.5 mm default painted text takes. A `Text` area that writes none therefore
// names a zero-size region today: the clip item is still pushed and still carries its run, with
// `size_dip` 0. That is today's behaviour, preserved on purpose -- the design records it as a likely
// bug -- so a change to it has to be a deliberate one.
TEST(resolution_text_clip_without_size_stays_empty) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\" Data=\"M 0 0 L 10 10\">"
      "<ofd:Clips><ofd:Clip><ofd:Area>"
      "<ofd:Text Boundary=\"0 0 10 10\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">A</ofd:TextCode></ofd:Text>"
      "</ofd:Area></ofd:Clip></ofd:Clips>"
      "</ofd:PathObject>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{3});
  const ClipItem* clip = clip_at(list, 0);
  REQUIRE(clip != nullptr);
  REQUIRE(clip->texts.size() == std::size_t{1});
  CHECK_EQ(clip->texts[0].size_dip, 0.0f);
  CHECK_EQ(clip->texts[0].utf8, std::string("A"));
  CHECK(path_at(list, 0) != nullptr);
  CHECK(clip_pop_at(list, 2));
}

// CT_Text's `Fill` defaults to true and `Stroke` to false, so hollow letters are the one case a
// document has to spell out: `Stroke="true" Fill="false"` with a pen width and a pen colour.
TEST(resolution_parses_a_hollow_text_object) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"9\" Boundary=\"14 116 129 12\" "
      "Stroke=\"true\" Fill=\"false\" LineWidth=\"0.35\">"
      "<ofd:StrokeColor Value=\"0 0 0\"/>"
      "<ofd:TextCode X=\"0\" Y=\"2.752\">HOLLOW</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"3\" Boundary=\"0 0 10 4\">"
      "<ofd:TextCode X=\"0\" Y=\"2.58\">solid</ofd:TextCode></ofd:TextObject>"
      // 表 45: `StrokeColor` 默认为透明色. A hollow object that names no pen colour anywhere
      // therefore paints nothing, instead of an outline the file never asked to be black.
      "<ofd:TextObject ID=\"3\" Font=\"10\" Size=\"9\" Boundary=\"0 0 10 9\" "
      "Stroke=\"true\" Fill=\"false\">"
      "<ofd:TextCode X=\"0\" Y=\"2\">pen</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  REQUIRE(drawn_count(list) == std::size_t{3});

  const GlyphRunItem* hollow = run_at(list, 0);
  REQUIRE(hollow != nullptr);
  CHECK_EQ(hollow->utf8, std::string("HOLLOW"));
  CHECK(!hollow->fill_text);
  CHECK(hollow->stroke_text);
  CHECK_EQ(hollow->stroke_width_dip, ofd::mm_to_dip(0.35f));
  // The pen's colour is the object's own `StrokeColor`, black at the unit's own Alpha of 255.
  CHECK_EQ(hollow->stroke_bgra, 0xFF000000u);

  // A text object that says nothing is filled and not stroked -- the CT_Text defaults.
  const GlyphRunItem* solid = run_at(list, 1);
  REQUIRE(solid != nullptr);
  CHECK(solid->fill_text);
  CHECK(!solid->stroke_text);

  const GlyphRunItem* colourless = run_at(list, 2);
  REQUIRE(colourless != nullptr);
  CHECK(colourless->stroke_text);
  CHECK_EQ(colourless->stroke_bgra, 0x00000000u);
}

// 表 34 gives every 图元 the same pen: `Cap`, `Join`, `MiterLimit`, `DashPattern` and `DashOffset`
// The pen's width decides a hollow run the same way it decides a path: `LineWidth="0"` draws no
// outline, so the run carries no pen -- no stroke flag and no stroke ramp -- and only its fill
// would show, which a hollow object turned off.
TEST(resolution_text_with_zero_line_width_does_not_stroke) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"9\" Boundary=\"0 0 20 12\" "
      "Stroke=\"true\" Fill=\"false\" LineWidth=\"0\">"
      "<ofd:StrokeColor Value=\"0 0 0\"/>"
      "<ofd:TextCode X=\"0\" Y=\"2.75\">ghost</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  const GlyphRunItem* run = only_run(list);
  REQUIRE(run != nullptr);
  CHECK(!run->fill_text);
  CHECK(!run->stroke_text);
  CHECK_EQ(run->stroke_width_dip, 0.0f);
  CHECK_EQ(run->stroke_gradient, -1);
}

// on the object, then the draw parameter it names, then the OFD default. A hollow title was drawn
// with the width and colour alone, so a document's dashed or beveled outline came out solid and
// square.
TEST(resolution_reads_the_pen_a_hollow_text_is_stroked_with) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:DrawParams>"
      "<ofd:DrawParam ID=\"3\" Cap=\"Square\" Join=\"Round\" MiterLimit=\"3\" "
      "DashPattern=\"2 4\" DashOffset=\"0.2\"/>"
      "</ofd:DrawParams>");

  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"9\" Stroke=\"true\" Fill=\"false\" "
      "Cap=\"Round\" Join=\"Bevel\" MiterLimit=\"2.5\" DashPattern=\"1 2\" "
      "DashOffset=\"0.5\" DrawParam=\"3\">"
      "<ofd:StrokeColor Value=\"0 0 0\"/>"
      "<ofd:TextCode X=\"0\" Y=\"2\">one</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"9\" Stroke=\"true\" Fill=\"false\" "
      "DrawParam=\"3\">"
      "<ofd:StrokeColor Value=\"0 0 0\"/>"
      "<ofd:TextCode X=\"0\" Y=\"2\">two</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>",
      resources);

  REQUIRE(list.items.size() == std::size_t{2});

  const GlyphRunItem* own = run_at(list, 0);
  REQUIRE(own != nullptr);
  CHECK(own->cap == ofd::CapStyle::Round);
  CHECK(own->join == ofd::JoinStyle::Bevel);
  CHECK_EQ(own->miter_limit, 2.5f);
  REQUIRE(own->dash.size() == std::size_t{2});
  CHECK_EQ(own->dash[0], ofd::mm_to_dip(1.0f));
  CHECK_EQ(own->dash[1], ofd::mm_to_dip(2.0f));
  CHECK_EQ(own->dash_offset_dip, ofd::mm_to_dip(0.5f));

  // Nothing on the object itself: the pen is the draw parameter's.
  const GlyphRunItem* inherited = run_at(list, 1);
  REQUIRE(inherited != nullptr);
  CHECK(inherited->cap == ofd::CapStyle::Square);
  CHECK(inherited->join == ofd::JoinStyle::Round);
  CHECK_EQ(inherited->miter_limit, 3.0f);
  REQUIRE(inherited->dash.size() == std::size_t{2});
  CHECK_EQ(inherited->dash[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(inherited->dash[1], ofd::mm_to_dip(4.0f));
  CHECK_EQ(inherited->dash_offset_dip, ofd::mm_to_dip(0.2f));
}

// A Boundary of zero sits on an object the document gave no area to; a missing Boundary is one it
// gave no origin instead. Both arrive as the same four numbers, and the display list carries the
// difference as where the run draws: a written Boundary places the run from its own origin, a missing
// one leaves the object's own coordinates as the page position, and a written box with no size shows
// nothing at all.
TEST(resolution_tells_a_written_boundary_from_a_missing_one) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"3\" Boundary=\"110 191 30 5\">"
      "<ofd:TextCode X=\"0\" Y=\"2.58\">a</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"3\">"
      "<ofd:TextCode X=\"0\" Y=\"2.58\">b</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"3\" Font=\"10\" Size=\"3\" Boundary=\"15 191 0 0\">"
      "<ofd:TextCode X=\"0\" Y=\"2.58\">c</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");

  // The written-but-empty box drops its unit: the page draws the other two runs.
  REQUIRE(drawn_count(list) == std::size_t{2});

  const GlyphRunItem* written = run_at(list, 0);
  REQUIRE(written != nullptr);
  CHECK_EQ(written->utf8, std::string("a"));
  CHECK_EQ(written->origin_x, ofd::mm_to_dip(110.0f));
  CHECK_EQ(written->origin_y, ofd::mm_to_dip(191.0f + 2.58f));

  const GlyphRunItem* missing = run_at(list, 1);
  REQUIRE(missing != nullptr);
  CHECK_EQ(missing->utf8, std::string("b"));
  CHECK_EQ(missing->origin_x, 0.0f);
  CHECK_EQ(missing->origin_y, ofd::mm_to_dip(2.58f));
}

// A Boundary the document wrote says the unit has an area; a value this layer cannot read leaves the
// area empty. The layout then drops the unit -- a box with no size shows nothing -- instead of
// drawing it at the origin, which is what a Boundary the file never wrote means.
TEST(resolution_keeps_a_written_boundary_it_could_not_read) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Boundary=\"garbage\" Data=\"M 0 0 L 10 10\"/>"
      "</ofd:Layer>");

  // The path's own data is drawable, so an item here would be the unit placed at the origin: the
  // written-but-unreadable box is what leaves the page empty.
  CHECK(list.items.empty());
}

TEST(resolution_parses_object_boundary) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Boundary=\"36 30 82.5 5.8\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"4\">text</ofd:TextCode>"
      "</ofd:TextObject>"
      "<ofd:PathObject ID=\"2\" Boundary=\"57.5 97.8 5 5\" Data=\"M 0 0 L 1 1\"/>"
      // A Boundary whose pieces are not four numbers places nothing at all.
      "<ofd:TextObject ID=\"3\" Boundary=\"1 2 3\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">bare</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");

  // A Boundary is the origin an object's own coordinates are measured from: the run starts at
  // (36, 30 + 4) mm and the path at (57.5, 97.8) mm. The third object's box cannot be read, so it
  // has no size and shows nothing.
  REQUIRE(drawn_count(list) == std::size_t{2});

  const GlyphRunItem* text = run_at(list, 0);
  REQUIRE(text != nullptr);
  CHECK_EQ(text->origin_x, ofd::mm_to_dip(36.0f));
  CHECK_EQ(text->origin_y, ofd::mm_to_dip(30.0f + 4.0f));

  const PathItem* path = path_at(list, 1);
  REQUIRE(path != nullptr);
  CHECK_EQ(path->transform[4], ofd::mm_to_dip(57.5f));
  CHECK_EQ(path->transform[5], ofd::mm_to_dip(97.8f));
}

TEST(resolution_parses_image_object) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:ImageObject ID=\"9\" ResourceID=\"100\" Boundary=\"10 20 30 40\" "
      "CTM=\"1 0 0 1 5 6\"/>"
      "<ofd:ImageObject ID=\"10\" ResourceID=\"101\"/>"
      "</ofd:Layer>");

  // One request per resource: the renderer decodes each file once for the page.
  REQUIRE(list.images.size() == std::size_t{2});
  CHECK_EQ(list.images[0].resource_id, std::string("100"));
  CHECK_EQ(list.images[1].resource_id, std::string("101"));
  REQUIRE(drawn_count(list) == std::size_t{2});

  const ImageItem* placed = image_at(list, 0);
  REQUIRE(placed != nullptr);
  CHECK_EQ(placed->image_index, 0);
  CHECK_EQ(placed->mask_index, -1);
  // A CTM that only translates leaves the picture filling its Boundary, so the box is the size; the
  // Boundary origin and the CTM's translation add up in the item's own matrix -- `dest_x`/`dest_y`
  // are the rectangle's own corner, and the placement is the transform's.
  CHECK_EQ(placed->dest_w, ofd::mm_to_dip(30.0f));
  CHECK_EQ(placed->dest_h, ofd::mm_to_dip(40.0f));
  CHECK_EQ(placed->dest_x, 0.0f);
  CHECK_EQ(placed->dest_y, 0.0f);
  CHECK_EQ(placed->transform[0], 1.0f);
  CHECK_EQ(placed->transform[1], 0.0f);
  CHECK_EQ(placed->transform[2], 0.0f);
  CHECK_EQ(placed->transform[3], 1.0f);
  CHECK_EQ(placed->transform[4], ofd::mm_to_dip(15.0f));
  CHECK_EQ(placed->transform[5], ofd::mm_to_dip(26.0f));
  CHECK_EQ(placed->opacity, 1.0f);

  // An image without a Boundary keeps a zero-sized box instead of vanishing, so the layout still
  // sees the object and can count it; it carries no CTM, so its matrix is the identity.
  const ImageItem* unsized = image_at(list, 1);
  REQUIRE(unsized != nullptr);
  CHECK_EQ(unsized->image_index, 1);
  CHECK_EQ(unsized->dest_w, 0.0f);
  CHECK_EQ(unsized->dest_h, 0.0f);
  CHECK_EQ(unsized->transform[4], 0.0f);
  CHECK_EQ(unsized->transform[5], 0.0f);
}

// `ImageMask` names the 二值图 that cuts the picture out (表 43): a resource of its own, read out of
// the package like the picture is, and absent when the object has no mask.
TEST(resolution_parses_an_image_mask) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:ImageObject ID=\"1\" ResourceID=\"301\" ImageMask=\"302\" Boundary=\"0 0 10 10\"/>"
      "<ofd:ImageObject ID=\"2\" ResourceID=\"301\" Boundary=\"0 0 10 10\"/>"
      "</ofd:Layer>");

  // The mask is a picture of its own, and the picture both objects place is read once.
  REQUIRE(list.images.size() == std::size_t{2});
  CHECK_EQ(list.images[0].resource_id, std::string("301"));
  CHECK_EQ(list.images[1].resource_id, std::string("302"));
  REQUIRE(drawn_count(list) == std::size_t{2});

  const ImageItem* masked = image_at(list, 0);
  REQUIRE(masked != nullptr);
  CHECK_EQ(masked->image_index, 0);
  CHECK_EQ(masked->mask_index, 1);

  const ImageItem* plain = image_at(list, 1);
  REQUIRE(plain != nullptr);
  CHECK_EQ(plain->image_index, 0);
  CHECK_EQ(plain->mask_index, -1);
}

// `Type` decides the slot a layer paints in, and an image's `Alpha` is the opacity it is laid down
// with. A slot is only visible as paint order, so each of the four layers the document writes is
// given a mark of its own: the background's draws first, the body's two -- the plain layer and the
// `Custom` one that has no slot but the body's -- in document order, and the foreground image last.
TEST(resolution_parses_layer_type_and_image_alpha) {
  // The document lists the layers in an order the slots do not paint in: the image's Foreground
  // layer comes first and the Background layer comes last, so a mark out of place falsifies the
  // slot of whichever layer it names.
  const DisplayList list = layout_written(
      "<ofd:Layer Type=\"Foreground\">"
      "<ofd:ImageObject ID=\"1\" ResourceID=\"7\" Boundary=\"0 0 10 10\" Alpha=\"64\"/>"
      "</ofd:Layer>"
      "<ofd:Layer><ofd:PathObject ID=\"2\" Data=\"M 1 0 L 2 0\"/></ofd:Layer>"
      "<ofd:Layer Type=\"Custom\"><ofd:PathObject ID=\"3\" Data=\"M 2 0 L 3 0\"/></ofd:Layer>"
      "<ofd:Layer Type=\"Background\"><ofd:PathObject ID=\"4\" Data=\"M 3 0 L 4 0\"/></ofd:Layer>");

  REQUIRE(drawn_count(list) == std::size_t{4});
  // Each path's first point names the layer it came from: background, plain, custom.
  const float marks[] = {3.0f, 1.0f, 2.0f};
  for (std::size_t index = 0; index < 3; ++index) {
    const PathItem* mark = path_at(list, index);
    REQUIRE(mark != nullptr);
    CHECK_EQ(mark->segs[0].x[0], ofd::mm_to_dip(marks[index]));
  }

  const ImageItem* image = image_at(list, 3);
  REQUIRE(image != nullptr);
  CHECK_EQ(image->opacity, 64.0f / 255.0f);
  CHECK_EQ(image->dest_w, ofd::mm_to_dip(10.0f));
}

TEST(resolution_skips_objects_marked_invisible) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Visible=\"false\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"2\" Visible=\"true\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:TextObject ID=\"4\" Visible=\"false\" Font=\"10\" Size=\"4\">"
      "<ofd:TextCode>hidden</ofd:TextCode></ofd:TextObject>"
      "<ofd:ImageObject ID=\"5\" Visible=\"false\" ResourceID=\"7\" Boundary=\"0 0 1 1\"/>"
      "</ofd:Layer>");

  // The invisible path, text and image are gone and the two paths that do not say are kept: two
  // items, both paths. Neither the hidden text nor the hidden image reaches the list, and an image
  // a unit hides is no file for the renderer to decode either.
  REQUIRE(list.items.size() == std::size_t{2});
  CHECK(path_at(list, 0) != nullptr);
  CHECK(path_at(list, 1) != nullptr);
  CHECK(list.images.empty());
}

// Page block groups are flattened into layers in document order; the page itself has no background of
// its own in OFD. A block's Boundary travels with each of its layers as the implicit clip, and one
// whose Boundary is not four numbers clips nothing.
TEST(resolution_parses_nested_pageblock_layers) {
  const DisplayList list = layout_written(
      "<ofd:Layer ID=\"1\"><ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\"/></ofd:Layer>"
      "<ofd:PageBlock ID=\"2\" Boundary=\"5 6 100 200\">"
      "<ofd:Layer ID=\"3\">"
      "<ofd:TextObject ID=\"3\" Font=\"1\" Size=\"4\">"
      "<ofd:TextCode X=\"1\" Y=\"1\">in block</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>"
      "</ofd:PageBlock>"
      // A page block whose Boundary is not four numbers clips nothing, and its layers
      // must still reach the page.
      "<ofd:PageBlock ID=\"4\" Boundary=\"1 2 3\">"
      "<ofd:Layer ID=\"5\">"
      "<ofd:ImageObject ID=\"5\" ResourceID=\"9\" Boundary=\"0 0 1 1\"/>"
      "</ofd:Layer>"
      "</ofd:PageBlock>");

  // A page-level layer is not clipped; the page block's Boundary brackets its layer's run; the block
  // with the unreadable Boundary brackets nothing at all, though the image in it carries a box of its
  // own. Three units paint: the path, the run and the image.
  REQUIRE(drawn_count(list) == std::size_t{3});
  CHECK(path_at(list, 0) != nullptr);

  const ClipItem* clip = clip_at(list, 1);
  REQUIRE(clip != nullptr);
  REQUIRE(clip->segs.size() == std::size_t{5});
  CHECK_EQ(clip->segs[0].x[0], ofd::mm_to_dip(5.0f));
  CHECK_EQ(clip->segs[0].x[1], ofd::mm_to_dip(6.0f));
  CHECK_EQ(clip->segs[1].x[0], ofd::mm_to_dip(105.0f));
  CHECK_EQ(clip->segs[1].x[1], ofd::mm_to_dip(6.0f));
  CHECK_EQ(clip->segs[2].x[0], ofd::mm_to_dip(105.0f));
  CHECK_EQ(clip->segs[2].x[1], ofd::mm_to_dip(206.0f));
  CHECK_EQ(clip->segs[3].x[0], ofd::mm_to_dip(5.0f));
  CHECK_EQ(clip->segs[3].x[1], ofd::mm_to_dip(206.0f));
  CHECK(clip->segs[4].kind == ofd::PathSeg::Kind::Close);

  const GlyphRunItem* text = run_at(list, 1);
  REQUIRE(text != nullptr);
  CHECK_EQ(text->utf8, std::string("in block"));
  CHECK_EQ(text->size_dip, ofd::mm_to_dip(4.0f));
  CHECK(clip_pop_at(list, 3));

  const ImageItem* image = image_at(list, 2);
  REQUIRE(image != nullptr);
  CHECK_EQ(image->image_index, 0);
  REQUIRE(list.images.size() == std::size_t{1});
  CHECK_EQ(list.images[0].resource_id, std::string("9"));
}

// CT_Layer extends CT_PageBlock, so a layer holds page blocks the same way a page block does: the
// objects in them are the layer's objects, in document order. A walk that only reads the layer's
// ascending objects throws away everything a generator grouped -- which is most of a page in some
// files.
TEST(resolution_collects_objects_nested_inside_a_layer_pageblock) {
  const DisplayList list = layout_written(
      "<ofd:Layer ID=\"1\">"
      "<ofd:TextObject ID=\"2\" Font=\"1\" Size=\"4\">"
      "<ofd:TextCode X=\"1\" Y=\"1\">first</ofd:TextCode></ofd:TextObject>"
      "<ofd:PageBlock ID=\"3\">"
      "<ofd:ImageObject ID=\"4\" ResourceID=\"9\" Boundary=\"0 0 1 1\"/>"
      "<ofd:PageBlock ID=\"5\">"
      "<ofd:PathObject ID=\"6\" Data=\"M 0 0 L 1 1\"/>"
      "</ofd:PageBlock>"
      "<ofd:TextObject ID=\"7\" Font=\"1\" Size=\"4\">"
      "<ofd:TextCode X=\"1\" Y=\"1\">last</ofd:TextCode></ofd:TextObject>"
      "</ofd:PageBlock>"
      "<ofd:ImageObject ID=\"8\" ResourceID=\"10\" Boundary=\"0 0 2 2\"/>"
      "</ofd:Layer>");

  // One layer, not one per block: a block only groups. Its objects paint in document order, and a
  // block inside a layer clips nothing, so no item here is bracketed.
  REQUIRE(drawn_count(list) == std::size_t{5});

  const GlyphRunItem* first = run_at(list, 0);
  REQUIRE(first != nullptr);
  CHECK_EQ(first->utf8, std::string("first"));

  const ImageItem* grouped = image_at(list, 1);
  REQUIRE(grouped != nullptr);
  CHECK_EQ(grouped->image_index, 0);

  CHECK(path_at(list, 2) != nullptr);

  const GlyphRunItem* after = run_at(list, 3);
  REQUIRE(after != nullptr);
  CHECK_EQ(after->utf8, std::string("last"));

  const ImageItem* sibling = image_at(list, 4);
  REQUIRE(sibling != nullptr);
  CHECK_EQ(sibling->image_index, 1);

  REQUIRE(list.images.size() == std::size_t{2});
  CHECK_EQ(list.images[0].resource_id, std::string("9"));
  CHECK_EQ(list.images[1].resource_id, std::string("10"));
}

// A page block inside a page block inherits the clip its container states; only a block that writes
// its own Boundary replaces it. Dropping the outer clip would paint a group's content outside the
// group.
TEST(resolution_nested_page_block_without_boundary_keeps_the_outer_clip) {
  const DisplayList list = layout_written(
      "<ofd:PageBlock ID=\"2\" Boundary=\"5 6 100 200\">"
      "<ofd:PageBlock ID=\"3\"><ofd:Layer ID=\"4\">"
      "<ofd:PathObject ID=\"5\" Data=\"M 0 0 L 1 1\"/>"
      "</ofd:Layer></ofd:PageBlock></ofd:PageBlock>");

  // The inner block writes no Boundary, so the layer keeps the outer one's box: push, object, pop.
  REQUIRE(list.items.size() == std::size_t{3});
  const ClipItem* clip = clip_at(list, 0);
  REQUIRE(clip != nullptr);
  REQUIRE(clip->segs.size() == std::size_t{5});
  CHECK(clip->segs[0].kind == ofd::PathSeg::Kind::MoveTo);
  CHECK_EQ(clip->segs[0].x[0], ofd::mm_to_dip(5.0f));
  CHECK_EQ(clip->segs[0].x[1], ofd::mm_to_dip(6.0f));
  CHECK_EQ(clip->segs[1].x[0], ofd::mm_to_dip(105.0f));
  CHECK_EQ(clip->segs[1].x[1], ofd::mm_to_dip(6.0f));
  CHECK_EQ(clip->segs[2].x[0], ofd::mm_to_dip(105.0f));
  CHECK_EQ(clip->segs[2].x[1], ofd::mm_to_dip(206.0f));
  CHECK_EQ(clip->segs[3].x[0], ofd::mm_to_dip(5.0f));
  CHECK_EQ(clip->segs[3].x[1], ofd::mm_to_dip(206.0f));
  CHECK(path_at(list, 0) != nullptr);
  CHECK(clip_pop_at(list, 2));
}

TEST(resolution_parses_path_object_data) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"7\" Data=\"M 10 20 L 30 40 C 1 2 3 4 5 6 Z\" LineWidth=\"0.8\" "
      "StrokeColor=\"#00FF00\" Fill=\"true\" FillColor=\"0.1 0.2 0.3\" Cap=\"Round\" "
      "Join=\"Round\" "
      "DashPattern=\"1 2\"/>"
      // No usable LineWidth keeps the 0.353 mm default, Fill="false" turns the fill off
      // even though FillColor is still written, and a CMYK stroke is read as four
      // components.
      "<ofd:PathObject ID=\"8\" Data=\"M 0 0 L 1 1\" LineWidth=\"wide\" Fill=\"false\" "
      "FillColor=\"#FFFFFF\" StrokeColor=\"0 0 0 0\"/>"
      // The `#RGB` shorthand repeats each digit, so #0F0 is full green.
      "<ofd:PathObject ID=\"9\" Data=\"M 0 0 L 1 1\" Fill=\"true\" FillColor=\"#0F0\"/>"
      // A non-finite component is not a colour this layer can use. std::from_chars reads
      // "nan" happily and a NaN component would survive any clamp, so the value as a whole
      // falls back to opaque black.
      "<ofd:PathObject ID=\"10\" Data=\"M 0 0 L 1 1\" Fill=\"true\" FillColor=\"nan 0 0\"/>"
      "</ofd:Layer>");

  REQUIRE(list.items.size() == std::size_t{4});

  const PathItem* stroked = path_at(list, 0);
  REQUIRE(stroked != nullptr);
  // The operators keep their order and their coordinates, in the object's own millimetres: `C`
  // closes the subpath in OFD -- `B` is the cubic -- so this data is a move, a line and the two
  // closes the `C` and the `Z` write, and the six numbers after the `C` belong to no operator.
  REQUIRE(stroked->segs.size() == std::size_t{4});
  CHECK(stroked->segs[0].kind == ofd::PathSeg::Kind::MoveTo);
  CHECK_EQ(stroked->segs[0].x[0], ofd::mm_to_dip(10.0f));
  CHECK_EQ(stroked->segs[0].x[1], ofd::mm_to_dip(20.0f));
  CHECK(stroked->segs[1].kind == ofd::PathSeg::Kind::LineTo);
  CHECK_EQ(stroked->segs[1].x[0], ofd::mm_to_dip(30.0f));
  CHECK_EQ(stroked->segs[1].x[1], ofd::mm_to_dip(40.0f));
  CHECK(stroked->segs[2].kind == ofd::PathSeg::Kind::Close);
  CHECK(stroked->segs[3].kind == ofd::PathSeg::Kind::Close);
  REQUIRE(stroked->stroke.has_value());
  CHECK_EQ(*stroked->stroke, 0xFF00FF00u);
  REQUIRE(stroked->fill.has_value());
  CHECK_EQ(*stroked->fill, 0xFF1A334Du);
  CHECK_EQ(stroked->stroke_width_dip, ofd::mm_to_dip(0.8f));
  REQUIRE(stroked->dash.size() == std::size_t{2});
  CHECK_EQ(stroked->dash[0], ofd::mm_to_dip(1.0f));
  CHECK_EQ(stroked->dash[1], ofd::mm_to_dip(2.0f));
  CHECK(stroked->cap == ofd::CapStyle::Round);
  CHECK(stroked->join == ofd::JoinStyle::Round);
  // No Boundary and no CTM: the object's own space is the page's.
  CHECK_EQ(stroked->transform[0], 1.0f);
  CHECK_EQ(stroked->transform[4], 0.0f);
  CHECK_EQ(stroked->transform[5], 0.0f);

  const PathItem* not_filled = path_at(list, 1);
  REQUIRE(not_filled != nullptr);
  CHECK_EQ(not_filled->stroke_width_dip, ofd::mm_to_dip(0.353f));
  CHECK(!not_filled->fill.has_value());
  REQUIRE(not_filled->stroke.has_value());
  // CMYK 0 0 0 0 is white: no ink and no black coverage.
  CHECK_EQ(*not_filled->stroke, 0xFFFFFFFFu);
  CHECK(not_filled->cap == ofd::CapStyle::Butt);
  CHECK(not_filled->join == ofd::JoinStyle::Miter);
  CHECK(not_filled->dash.empty());

  const PathItem* shorthand = path_at(list, 2);
  REQUIRE(shorthand != nullptr);
  REQUIRE(shorthand->fill.has_value());
  CHECK_EQ(*shorthand->fill, 0xFF00FF00u);

  const PathItem* not_a_number = path_at(list, 3);
  REQUIRE(not_a_number != nullptr);
  REQUIRE(not_a_number->fill.has_value());
  CHECK_EQ(*not_a_number->fill, 0xFF000000u);
}

TEST(resolution_reads_abbreviated_data_element) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      // OFD's own spelling of path data is the element; the whitespace around it is not part
      // of the data.
      "<ofd:PathObject ID=\"1\" Boundary=\"68.5 17.8 73 0.4\">"
      "<ofd:AbbreviatedData>M 0 0.2 L 73 0.2</ofd:AbbreviatedData>"
      "</ofd:PathObject>"
      // The Data attribute wins when an object carries both spellings.
      "<ofd:PathObject ID=\"2\" Data=\"M 1 1 L 2 2\">"
      "<ofd:AbbreviatedData>M 3 3 L 4 4</ofd:AbbreviatedData>"
      "</ofd:PathObject>"
      "</ofd:Layer>");

  REQUIRE(drawn_count(list) == std::size_t{2});

  const PathItem* element = path_at(list, 0);
  REQUIRE(element != nullptr);
  REQUIRE(element->segs.size() == std::size_t{2});
  CHECK_EQ(element->segs[0].x[0], 0.0f);
  CHECK_EQ(element->segs[0].x[1], ofd::mm_to_dip(0.2f));
  CHECK_EQ(element->segs[1].x[0], ofd::mm_to_dip(73.0f));
  CHECK_EQ(element->segs[1].x[1], ofd::mm_to_dip(0.2f));
  // The Boundary places the path on the page: it is the item's translation.
  CHECK_EQ(element->transform[4], ofd::mm_to_dip(68.5f));
  CHECK_EQ(element->transform[5], ofd::mm_to_dip(17.8f));

  const PathItem* attribute = path_at(list, 1);
  REQUIRE(attribute != nullptr);
  REQUIRE(attribute->segs.size() == std::size_t{2});
  CHECK_EQ(attribute->segs[0].x[0], ofd::mm_to_dip(1.0f));
  CHECK_EQ(attribute->segs[0].x[1], ofd::mm_to_dip(1.0f));
  CHECK_EQ(attribute->segs[1].x[0], ofd::mm_to_dip(2.0f));
  CHECK_EQ(attribute->segs[1].x[1], ofd::mm_to_dip(2.0f));
}

// 表 2: ST_Box is "x y w h". A box at (10, 20) that is 210 by 297 mm is 210 by 297, not the
// 200 by 277 its far corner arithmetic used to give.
TEST(resolution_page_area_with_an_origin_keeps_its_own_size) {
  const std::string text =
      std::string("<?xml version=\"1.0\" encoding=\"UTF-8\"?>") +
      "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
      "<ofd:Area><ofd:PhysicalBox>10 20 210 297</ofd:PhysicalBox></ofd:Area>"
      "<ofd:Content><ofd:Layer/></ofd:Content></ofd:Page>";
  pugi::xml_document doc;
  const pugi::xml_node root = page_root_written(doc, text);
  REQUIRE(root);
  const Page page = ofd::schema::parse_page(root);

  LayoutInput in;
  in.content = &page;
  const DisplayList list = test::without_page_clip(ofd::layout_page(in));
  CHECK_EQ(list.width_dip, ofd::mm_to_dip(210.0f));
  CHECK_EQ(list.height_dip, ofd::mm_to_dip(297.0f));
}

// 表 12: a page that writes no Area uses its template page's; with neither, the size stays unset
// on the page and the layout falls back to the document's PageArea.
TEST(resolution_page_area_falls_back_to_its_template_then_the_document) {
  pugi::xml_document page_doc;
  const pugi::xml_node page_root = page_root_written(
      page_doc,
      "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
      "<ofd:Content><ofd:Layer/></ofd:Content></ofd:Page>");
  REQUIRE(page_root);
  const Page page = ofd::schema::parse_page(page_root);

  pugi::xml_document template_doc;
  const pugi::xml_node template_root = page_root_written(
      template_doc,
      "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
      "<ofd:Area><ofd:PhysicalBox>0 0 120 80</ofd:PhysicalBox></ofd:Area>"
      "<ofd:Content><ofd:Layer/></ofd:Content></ofd:Page>");
  REQUIRE(template_root);
  const Page template_page = ofd::schema::parse_page(template_root);

  LayoutInput in;
  in.content = &page;
  const DisplayList unset = test::without_page_clip(ofd::layout_page(in));
  CHECK_EQ(unset.width_dip, 0.0f);
  CHECK_EQ(unset.height_dip, 0.0f);

  // The template page's area answers when the page writes none of its own.
  in.templates.push_back(ofd::TemplatePage{&template_page, ofd::PaintOrder::Background});
  const DisplayList from_template = test::without_page_clip(ofd::layout_page(in));
  CHECK_EQ(from_template.width_dip, ofd::mm_to_dip(120.0f));
  CHECK_EQ(from_template.height_dip, ofd::mm_to_dip(80.0f));

  // An own area is never overridden.
  pugi::xml_document own_doc;
  const pugi::xml_node own_root = page_root_written(
      own_doc,
      "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
      "<ofd:Area><ofd:PhysicalBox>0 0 10 20</ofd:PhysicalBox></ofd:Area>"
      "<ofd:Content><ofd:Layer/></ofd:Content></ofd:Page>");
  REQUIRE(own_root);
  const Page own = ofd::schema::parse_page(own_root);
  LayoutInput own_in;
  own_in.content = &own;
  own_in.templates = in.templates;
  const DisplayList own_list = test::without_page_clip(ofd::layout_page(own_in));
  CHECK_EQ(own_list.width_dip, ofd::mm_to_dip(10.0f));
  CHECK_EQ(own_list.height_dip, ofd::mm_to_dip(20.0f));

  // With neither, Document.xml's PageArea answers.
  ofd::PageInfo info;
  info.width_mm = 210.0f;
  info.height_mm = 297.0f;
  LayoutInput document_in;
  document_in.content = &page;
  document_in.page = &info;
  const DisplayList document_list = test::without_page_clip(ofd::layout_page(document_in));
  CHECK_EQ(document_list.width_dip, ofd::mm_to_dip(210.0f));
  CHECK_EQ(document_list.height_dip, ofd::mm_to_dip(297.0f));
}

// 表 12: the size comes from the first template in *document* order, not from the first of the
// slot that paints first. The Body template is listed first and the Background one second, so a
// walk that went by slot would answer 200 by 80 instead of 100 by 140.
TEST(resolution_page_area_comes_from_the_first_template_in_document_order) {
  pugi::xml_document body_doc;
  const pugi::xml_node body_root = page_root_written(
      body_doc,
      "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
      "<ofd:Area><ofd:PhysicalBox>0 0 100 140</ofd:PhysicalBox></ofd:Area>"
      "</ofd:Page>");
  REQUIRE(body_root);
  const Page body_template = ofd::schema::parse_page(body_root);

  pugi::xml_document background_doc;
  const pugi::xml_node background_root = page_root_written(
      background_doc,
      "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
      "<ofd:Area><ofd:PhysicalBox>0 0 200 80</ofd:PhysicalBox></ofd:Area>"
      "</ofd:Page>");
  REQUIRE(background_root);
  const Page background_template = ofd::schema::parse_page(background_root);

  pugi::xml_document doc;
  const pugi::xml_node root = page_root_written(
      doc,
      "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
      "<ofd:Template TemplateID=\"2\" ZOrder=\"Body\"/>"
      "<ofd:Template TemplateID=\"3\" ZOrder=\"Background\"/>"
      "<ofd:Content><ofd:Layer/></ofd:Content></ofd:Page>");
  REQUIRE(root);
  const Page page = ofd::schema::parse_page(root);
  REQUIRE(page.templates.size() == 2u);

  LayoutInput in;
  in.content = &page;
  in.templates.push_back(
      ofd::TemplatePage{&body_template, ofd::paint_order_of(page.templates[0].z_order)});
  in.templates.push_back(
      ofd::TemplatePage{&background_template, ofd::paint_order_of(page.templates[1].z_order)});
  const DisplayList list = test::without_page_clip(ofd::layout_page(in));
  CHECK_EQ(list.width_dip, ofd::mm_to_dip(100.0f));
  CHECK_EQ(list.height_dip, ofd::mm_to_dip(140.0f));
}

// 表 49: the group's content is the CompositeGraphicUnit its ResourceID names, not inline
// children.
TEST(resolution_composite_draws_the_resource_the_standard_names) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:CompositeGraphicUnits><ofd:CompositeGraphicUnit ID=\"9\" Width=\"10\" Height=\"4\">"
      "<ofd:Content><ofd:TextObject ID=\"1\" Font=\"1\" Size=\"3\" Boundary=\"0 0 10 4\">"
      "<ofd:TextCode X=\"0\" Y=\"2\">A</ofd:TextCode></ofd:TextObject></ofd:Content>"
      "</ofd:CompositeGraphicUnit></ofd:CompositeGraphicUnits>");
  const DisplayList list = layout_written(
      "<ofd:Layer><ofd:CompositeObject ID=\"2\" ResourceID=\"9\" Boundary=\"0 0 10 4\"/>"
      "</ofd:Layer>",
      resources);

  const GlyphRunItem* text = only_run(list);
  REQUIRE(text != nullptr);
  CHECK_EQ(text->utf8, std::string("A"));
  CHECK_EQ(text->size_dip, ofd::mm_to_dip(3.0f));
  // The group's own frame places the child: its TextCode's Y is in the group's space.
  CHECK_EQ(text->origin_y, ofd::mm_to_dip(2.0f));
}

// A composite is a graphic unit like any other: `Visible="false"` on the group, or on a child it
// holds, keeps that object off the page. The walk applies the same test to every object it meets,
// so the group's own switch and its children's behave alike.
TEST(resolution_an_invisible_composite_and_its_invisible_children_draw_nothing) {
  const DisplayList list = layout_written(
      "<ofd:Layer>"
      // A visible group holding one visible child and one the document hid: one mark.
      "<ofd:CompositeObject ID=\"1\" Boundary=\"0 0 10 10\">"
      "<ofd:PathObject ID=\"2\" Data=\"M 1 0 L 2 0\"/>"
      "<ofd:PathObject ID=\"3\" Visible=\"false\" Data=\"M 3 0 L 4 0\"/>"
      "</ofd:CompositeObject>"
      // A group the document hid: its visible child draws nothing either.
      "<ofd:CompositeObject ID=\"4\" Visible=\"false\" Boundary=\"0 0 10 10\">"
      "<ofd:PathObject ID=\"5\" Data=\"M 5 0 L 6 0\"/>"
      "</ofd:CompositeObject>"
      "</ofd:Layer>");

  REQUIRE(drawn_count(list) == std::size_t{1});
  const PathItem* mark = path_at(list, 0);
  REQUIRE(mark != nullptr);
  CHECK_EQ(mark->segs[0].x[0], ofd::mm_to_dip(1.0f));
}

// A CompositeGraphicUnit may name itself again in the objects a group reaches. The walk bounds how
// deep it descends instead of recursing until the stack runs out: the unit holds one mark per
// level, so the item count is where it stopped.
TEST(resolution_composite_resource_cycle_stays_bounded) {
  const ofd::ResourceSet resources = resources_written(
      "<ofd:CompositeGraphicUnits><ofd:CompositeGraphicUnit ID=\"9\" Width=\"10\" Height=\"10\">"
      "<ofd:Content>"
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:CompositeObject ID=\"2\" ResourceID=\"9\"/>"
      "</ofd:Content></ofd:CompositeGraphicUnit></ofd:CompositeGraphicUnits>");
  const DisplayList list = layout_written(
      "<ofd:Layer><ofd:CompositeObject ID=\"3\" ResourceID=\"9\" Boundary=\"0 0 10 10\"/>"
      "</ofd:Layer>",
      resources);

  REQUIRE(drawn_count(list) == static_cast<std::size_t>(ofd::kMaxContainerDepth));
  CHECK_EQ(ofd::kMaxContainerDepth, 64);
  for (std::size_t index = 0; index < drawn_count(list); ++index) {
    CHECK(path_at(list, index) != nullptr);
  }
}
