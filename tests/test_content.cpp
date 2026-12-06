// Not built: ported to tests/test_layout_resolution.cpp by tasks 6-9 (see the plan).
#include "ofd_fixture.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "ofd/color.hpp"
#include "ofd/content.hpp"
#include "ofd/resources.hpp"
#include "ofd/types.hpp"
#include "ofd/xml.hpp"
#include "test_framework.hpp"

using ofd::test::as_bytes;
using ofd::test::parse_page_root;
using ofd::test::parse_res_root;
using ofd::test::throws;

namespace {

// The `index`-th object of the `layer`-th layer as `T`, or nullptr when the model holds
// something else there -- keeps a test reading like the document it describes while every
// lookup stays bounds-checked before a REQUIRE.
template <typename T>
const T* object_at(const ofd::PageContent& page, std::size_t layer, std::size_t index) {
  if (layer >= page.layers.size()) {
    return nullptr;
  }
  const std::vector<ofd::ContentObject>& objects = page.layers[layer].objects;
  if (index >= objects.size()) {
    return nullptr;
  }
  return std::get_if<T>(&objects[index]);
}

// `inner` wrapped in `levels` nested OFD containers, the shape a hostile document takes
// when it tries to make a parser recurse once per wrapper. Each wrapper declares the OFD
// namespace itself, so the walk has to bound the descent rather than let `xml`'s
// 256-ancestor namespace lookup stop it.
std::string wrapped_in_containers(int levels, std::string_view inner) {
  std::string xml;
  for (int level = 0; level < levels; ++level) {
    xml += "<ofd:Container xmlns:ofd=\"http://www.ofdspec.org/2016\">";
  }
  xml += inner;
  for (int level = 0; level < levels; ++level) {
    xml += "</ofd:Container>";
  }
  return xml;
}

}  // namespace

TEST(content_parses_text_object) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer ID=\"1\">"
      "<ofd:TextObject ID=\"5\" Font=\"10\" Size=\"4.2\" FillColor=\"#FF0000\" Alpha=\"128\">"
      "<ofd:TextCode X=\"3\" Y=\"4.5\" DeltaX=\"2.1 2.1\">Hi</ofd:TextCode>"
      "</ofd:TextObject>"
      "<ofd:TextObject ID=\"6\"><ofd:TextCode>bare</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  // The fixture's Area carries the page size, and one layer holds both objects.
  CHECK_EQ(page.width_mm, 210.0f);
  CHECK_EQ(page.height_mm, 297.0f);
  REQUIRE(page.layers.size() == std::size_t{1});
  REQUIRE(page.layers[0].objects.size() == std::size_t{2});

  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(text != nullptr);
  CHECK_EQ(text->id, std::string("5"));
  CHECK_EQ(text->font_id, std::string("10"));
  CHECK_EQ(text->size_mm, 4.2f);
  CHECK(text->fill.color.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(text->fill.color.c[0], 1.0f);
  CHECK_EQ(text->fill.color.c[1], 0.0f);
  CHECK_EQ(text->fill.color.c[2], 0.0f);
  CHECK_EQ(text->alpha, 128);
  CHECK(!text->ctm.has_value());
  REQUIRE(text->codes.size() == std::size_t{1});
  CHECK_EQ(text->codes[0].text, std::string("Hi"));
  CHECK_EQ(text->codes[0].x, 3.0f);
  CHECK_EQ(text->codes[0].y, 4.5f);

  // A text object that names neither Font nor Size keeps the OFD defaults: no font, a
  // 3.5 mm size and opaque black text.
  const ofd::TextObject* bare = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(bare != nullptr);
  CHECK_EQ(bare->id, std::string("6"));
  CHECK_EQ(bare->font_id, std::string());
  CHECK_EQ(bare->size_mm, 3.5f);
  CHECK_EQ(bare->alpha, 255);
  CHECK(bare->fill.color.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(bare->fill.color.c[0], 0.0f);
  CHECK_EQ(bare->fill.color.alpha, 1.0f);
  REQUIRE(bare->codes.size() == std::size_t{1});
  CHECK_EQ(bare->codes[0].text, std::string("bare"));
  CHECK_EQ(bare->codes[0].x, 0.0f);
  CHECK_EQ(bare->codes[0].y, 0.0f);
  CHECK(bare->codes[0].delta_x_mm.empty());
}

TEST(content_text_deltax_list_parsed) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"4\" DeltaX=\"1.2 3.4\">ab</ofd:TextCode>"
      "</ofd:TextObject>"
      // One unusable entry drops the whole list: keeping the readable part would shift
      // every glyph after the hole, so the layout layer falls back to font metrics.
      "<ofd:TextObject ID=\"2\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"4\" DeltaX=\"1.2 x 3.4\">abc</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::TextObject* listed = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(listed != nullptr);
  REQUIRE(listed->codes.size() == std::size_t{1});
  REQUIRE(listed->codes[0].delta_x_mm.size() == std::size_t{2});
  CHECK_EQ(listed->codes[0].delta_x_mm[0], 1.2f);
  CHECK_EQ(listed->codes[0].delta_x_mm[1], 3.4f);

  const ofd::TextObject* broken = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(broken != nullptr);
  REQUIRE(broken->codes.size() == std::size_t{1});
  CHECK(broken->codes[0].delta_x_mm.empty());
}

TEST(content_parses_multiple_textcodes) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"1\" Y=\"5\" DeltaX=\"2\">one</ofd:TextCode>"
      "<ofd:TextCode X=\"9\" Y=\"15\" DeltaX=\"3 4\">two</ofd:TextCode>"
      "</ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"7\" Y=\"7\">three</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::TextObject* first = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(first != nullptr);
  REQUIRE(first->codes.size() == std::size_t{2});
  CHECK_EQ(first->codes[0].text, std::string("one"));
  CHECK_EQ(first->codes[0].x, 1.0f);
  CHECK_EQ(first->codes[0].y, 5.0f);
  REQUIRE(first->codes[0].delta_x_mm.size() == std::size_t{1});
  CHECK_EQ(first->codes[0].delta_x_mm[0], 2.0f);
  CHECK_EQ(first->codes[1].text, std::string("two"));
  CHECK_EQ(first->codes[1].x, 9.0f);
  CHECK_EQ(first->codes[1].y, 15.0f);
  REQUIRE(first->codes[1].delta_x_mm.size() == std::size_t{2});
  CHECK_EQ(first->codes[1].delta_x_mm[0], 3.0f);
  CHECK_EQ(first->codes[1].delta_x_mm[1], 4.0f);

  // The second object keeps its own single code: codes never leak across objects.
  const ofd::TextObject* second = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(second != nullptr);
  REQUIRE(second->codes.size() == std::size_t{1});
  CHECK_EQ(second->codes[0].text, std::string("three"));
  CHECK_EQ(second->codes[0].x, 7.0f);
  CHECK(second->codes[0].delta_x_mm.empty());
}

TEST(content_textcode_takes_the_x_and_y_it_leaves_out) {
  // 表 46: “当 X 不出现，则采用上一个 TextCode 的 X 值”，Y 同。A block of text is written as one
  // code per line, each carrying only the coordinate that moved -- so a code that leaves X out
  // starts where the code before it started, not at the object's corner.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"3\" Y=\"5\">ab</ofd:TextCode>"
      "<ofd:TextCode Y=\"9\">cd</ofd:TextCode>"
      "<ofd:TextCode>ef</ofd:TextCode>"
      "<ofd:TextCode X=\"7\">gh</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(text != nullptr);
  REQUIRE(text->codes.size() == std::size_t{4});

  CHECK_EQ(text->codes[0].x, 3.0f);
  CHECK_EQ(text->codes[0].y, 5.0f);
  // Only Y moved, so the new row starts at the column the row above started at.
  CHECK_EQ(text->codes[1].x, 3.0f);
  CHECK_EQ(text->codes[1].y, 9.0f);
  // Neither attribute: both come from the code before it.
  CHECK_EQ(text->codes[2].x, 3.0f);
  CHECK_EQ(text->codes[2].y, 9.0f);
  // Only X moved: the row stays where the code before it put it.
  CHECK_EQ(text->codes[3].x, 7.0f);
  CHECK_EQ(text->codes[3].y, 9.0f);
}

TEST(content_path_without_a_colour_is_stroked_in_the_default_ink) {
  // Real e-invoices lean on this: the circled symbol before a capital amount is a PathObject
  // with geometry, a LineWidth and no colour at all, and every reader draws it. Losing it
  // leaves a gap in the line -- so an unpainted path is stroked in black, while Stroke="false"
  // still suppresses the stroke and a declared fill keeps the stroke absent.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Boundary=\"57.5 97.8 5 5\" LineWidth=\"0.5\">"
      "<ofd:AbbreviatedData>M 10.07 5.54 B 10.07 3.04 8.04 1 5.53 1 M 2.3 2.3 L 8.7 8.7"
      "</ofd:AbbreviatedData></ofd:PathObject>"
      "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 1 1\" Stroke=\"false\"/>"
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\" Fill=\"true\" FillColor=\"#FF0000\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::PathObject* bare = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(bare != nullptr);
  REQUIRE(bare->stroke.has_value());
  CHECK_EQ(ofd::to_bgra(bare->stroke->color), 0xFF000000u);
  CHECK(!bare->fill.has_value());

  const ofd::PathObject* suppressed = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(suppressed != nullptr);
  CHECK(!suppressed->stroke.has_value());
  CHECK(!suppressed->fill.has_value());

  const ofd::PathObject* filled = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(filled != nullptr);
  CHECK(!filled->stroke.has_value());
  REQUIRE(filled->fill.has_value());
}

TEST(content_fills_a_path_only_when_it_asks_to_be_filled) {
  // 表 35: `Fill` 默认 false. A `FillColor` on an object that never asked to be filled is a colour
  // the file wrote and did not ask to show; every sample the standard gives writes `Fill="true"`
  // on the shapes it means to fill. The pen is the other default -- `Stroke` is true and its
  // colour black -- so a path that asked for neither still gets its line.
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(
      res_doc,
      "<ofd:DrawParams>"
      "<ofd:DrawParam ID=\"2\"><ofd:FillColor Value=\"0 255 0\"/></ofd:DrawParam>"
      "</ofd:DrawParams>");
  REQUIRE(res_root);
  const ofd::ResourceSet resources = ofd::parse_resources(res_root);

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root, resources);

  const ofd::PathObject* colourless_fill = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(colourless_fill != nullptr);
  CHECK(!colourless_fill->fill.has_value());
  REQUIRE(colourless_fill->stroke.has_value());
  CHECK_EQ(ofd::to_bgra(colourless_fill->stroke->color), 0xFF000000u);

  const ofd::PathObject* filled = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(filled != nullptr);
  REQUIRE(filled->fill.has_value());
  CHECK_EQ(ofd::to_bgra(filled->fill->color), 0xFFFF0000u);
  CHECK(!filled->stroke.has_value());

  const ofd::PathObject* inherited = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(inherited != nullptr);
  REQUIRE(inherited->fill.has_value());
  CHECK_EQ(ofd::to_bgra(inherited->fill->color), 0xFF00FF00u);

  // 表35's other default: `Stroke` is true and `StrokeColor` black, so a path that asks only for a
  // fill -- and names no colour for it -- is the black outline of its own shape.
  const ofd::PathObject* transparent = object_at<ofd::PathObject>(page, 0, 3);
  REQUIRE(transparent != nullptr);
  CHECK(!transparent->fill.has_value());
  REQUIRE(transparent->stroke.has_value());
  CHECK_EQ(ofd::to_bgra(transparent->stroke->color), 0xFF000000u);

  const ofd::PathObject* off = object_at<ofd::PathObject>(page, 0, 4);
  REQUIRE(off != nullptr);
  CHECK(!off->fill.has_value());
}

TEST(content_parses_path_object_data) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::PathObject* stroked = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(stroked != nullptr);
  CHECK_EQ(stroked->id, std::string("7"));
  // Path data is passed through verbatim: parsing the operators belongs to the layout
  // layer, which is the only place that knows how to approximate arcs.
  CHECK_EQ(stroked->data, std::string("M 10 20 L 30 40 C 1 2 3 4 5 6 Z"));
  CHECK_EQ(stroked->line_width_mm, 0.8f);
  REQUIRE(stroked->stroke.has_value());
  CHECK(stroked->stroke->color.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(stroked->stroke->color.c[0], 0.0f);
  CHECK_EQ(stroked->stroke->color.c[1], 1.0f);
  CHECK_EQ(stroked->stroke->color.c[2], 0.0f);
  REQUIRE(stroked->fill.has_value());
  CHECK(stroked->fill->color.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(stroked->fill->color.c[0], 0.1f);
  CHECK_EQ(stroked->fill->color.c[1], 0.2f);
  CHECK_EQ(stroked->fill->color.c[2], 0.3f);
  CHECK_EQ(stroked->dash_pattern, std::string("1 2"));
  CHECK(stroked->cap == ofd::CapStyle::Round);
  CHECK(stroked->join == ofd::JoinStyle::Round);
  CHECK(!stroked->ctm.has_value());

  const ofd::PathObject* not_filled = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(not_filled != nullptr);
  CHECK_EQ(not_filled->line_width_mm, 0.353f);
  CHECK(!not_filled->fill.has_value());
  REQUIRE(not_filled->stroke.has_value());
  CHECK(not_filled->stroke->color.kind == ofd::Color::Kind::Cmyk);
  CHECK_EQ(not_filled->stroke->color.c[0], 0.0f);
  CHECK_EQ(not_filled->stroke->color.c[3], 0.0f);
  CHECK(not_filled->cap == ofd::CapStyle::Butt);
  CHECK(not_filled->join == ofd::JoinStyle::Miter);
  CHECK_EQ(not_filled->dash_pattern, std::string());

  const ofd::PathObject* shorthand = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(shorthand != nullptr);
  REQUIRE(shorthand->fill.has_value());
  CHECK(shorthand->fill->color.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(shorthand->fill->color.c[0], 0.0f);
  CHECK_EQ(shorthand->fill->color.c[1], 1.0f);
  CHECK_EQ(shorthand->fill->color.c[2], 0.0f);

  const ofd::PathObject* not_a_number = object_at<ofd::PathObject>(page, 0, 3);
  REQUIRE(not_a_number != nullptr);
  REQUIRE(not_a_number->fill.has_value());
  CHECK(not_a_number->fill->color.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(not_a_number->fill->color.c[0], 0.0f);
  CHECK_EQ(not_a_number->fill->color.c[1], 0.0f);
  CHECK_EQ(not_a_number->fill->color.c[2], 0.0f);
  CHECK_EQ(not_a_number->fill->color.alpha, 1.0f);
}

TEST(content_pen_style_comes_from_the_object_then_its_draw_param) {
  // 表34: the unit's own LineWidth/Cap/Join/MiterLimit/DashOffset override the draw parameter's,
  // and a field the parameter leaves out comes from the one its `Relative` names.
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(
      res_doc,
      "<ofd:DrawParams>"
      "<ofd:DrawParam ID=\"30\" LineWidth=\"0.9\" Cap=\"Round\" Relative=\"31\"/>"
      "<ofd:DrawParam ID=\"31\" Join=\"Bevel\" MiterLimit=\"7\" DashPattern=\"2 3\" "
      "DashOffset=\"0.5\"/>"
      "</ofd:DrawParams>");
  REQUIRE(res_root);
  const ofd::ResourceSet resources = ofd::parse_resources(res_root);

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer DrawParam=\"30\">"
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 0\"/>"
      "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 1 0\" LineWidth=\"3\" Cap=\"Square\" "
      "Join=\"Bevel\" MiterLimit=\"2.5\" DashOffset=\"1.5\" Alpha=\"40\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root, resources);

  const ofd::PathObject* inherited = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(inherited != nullptr);
  CHECK_EQ(inherited->line_width_mm, 0.9f);
  CHECK(inherited->cap == ofd::CapStyle::Round);
  CHECK(inherited->join == ofd::JoinStyle::Bevel);
  CHECK_EQ(inherited->miter_limit, 7.0f);
  CHECK_EQ(inherited->dash_pattern, std::string("2 3"));
  CHECK_EQ(inherited->dash_offset_mm, 0.5f);
  CHECK_EQ(inherited->alpha, 255);

  const ofd::PathObject* own = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(own != nullptr);
  CHECK_EQ(own->line_width_mm, 3.0f);
  CHECK(own->cap == ofd::CapStyle::Square);
  CHECK(own->join == ofd::JoinStyle::Bevel);
  CHECK_EQ(own->miter_limit, 2.5f);
  CHECK_EQ(own->dash_offset_mm, 1.5f);
  CHECK_EQ(own->alpha, 40);
  // A field the object leaves out is the chain's, not the object's.
  CHECK_EQ(own->dash_pattern, std::string("2 3"));
}

TEST(content_parses_layer_type_and_image_alpha) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer Type=\"Foreground\">"
      "<ofd:ImageObject ID=\"1\" ResourceID=\"7\" Boundary=\"0 0 10 10\" Alpha=\"64\"/>"
      "</ofd:Layer>"
      "<ofd:Layer Type=\"Background\"/>"
      "<ofd:Layer/>"
      // `Custom` has no slot of its own and paints with the body.
      "<ofd:Layer Type=\"Custom\"/>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  REQUIRE(page.layers.size() == std::size_t{4});
  CHECK(page.layers[0].order == ofd::PaintOrder::Foreground);
  CHECK(page.layers[1].order == ofd::PaintOrder::Background);
  CHECK(page.layers[2].order == ofd::PaintOrder::Body);
  CHECK(page.layers[3].order == ofd::PaintOrder::Body);

  const ofd::ImageObject* image = object_at<ofd::ImageObject>(page, 0, 0);
  REQUIRE(image != nullptr);
  CHECK_EQ(image->alpha, 64);
}

TEST(content_reads_a_one_component_colour_as_gray) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\" FillColor=\"0.5\"/>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"4\" FillColor=\"0.25\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">gray</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  // OFD writes a gray colour as one component, the way its ColorSpace says; reading it as an
  // RGB triple would leave the three channels at 0 and paint opaque black instead.
  const ofd::PathObject* path = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->fill.has_value());
  CHECK(path->fill->color.kind == ofd::Color::Kind::Gray);
  CHECK_EQ(path->fill->color.c[0], 0.5f);

  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(text != nullptr);
  CHECK(text->fill.color.kind == ofd::Color::Kind::Gray);
  CHECK_EQ(text->fill.color.c[0], 0.25f);
}

TEST(content_parses_image_object) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:ImageObject ID=\"9\" ResourceID=\"100\" Boundary=\"10 20 30 40\" "
      "CTM=\"1 0 0 1 5 6\"/>"
      "<ofd:ImageObject ID=\"10\" ResourceID=\"101\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::ImageObject* placed = object_at<ofd::ImageObject>(page, 0, 0);
  REQUIRE(placed != nullptr);
  CHECK_EQ(placed->id, std::string("9"));
  CHECK_EQ(placed->resource_id, std::string("100"));
  CHECK_EQ(placed->boundary.x, 10.0f);
  CHECK_EQ(placed->boundary.y, 20.0f);
  CHECK_EQ(placed->boundary.w, 30.0f);
  CHECK_EQ(placed->boundary.h, 40.0f);
  REQUIRE(placed->ctm.has_value());
  CHECK_EQ(placed->ctm->a, 1.0f);
  CHECK_EQ(placed->ctm->d, 1.0f);
  CHECK_EQ(placed->ctm->e, 5.0f);
  CHECK_EQ(placed->ctm->f, 6.0f);

  // An image without a Boundary keeps a zero-sized box instead of vanishing, so the
  // layout layer still sees the object and can count it.
  const ofd::ImageObject* unsized = object_at<ofd::ImageObject>(page, 0, 1);
  REQUIRE(unsized != nullptr);
  CHECK_EQ(unsized->resource_id, std::string("101"));
  CHECK_EQ(unsized->boundary.x, 0.0f);
  CHECK_EQ(unsized->boundary.y, 0.0f);
  CHECK_EQ(unsized->boundary.w, 0.0f);
  CHECK_EQ(unsized->boundary.h, 0.0f);
  CHECK(!unsized->ctm.has_value());
}

TEST(content_parses_nested_pageblock_layers) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  // Page block groups are flattened into layers in document order; the page itself has no
  // background of its own in OFD.
  REQUIRE(page.layers.size() == std::size_t{3});
  CHECK(!page.background.has_value());

  // A page-level layer is not clipped.
  CHECK(!page.layers[0].clip.has_value());
  REQUIRE(page.layers[0].objects.size() == std::size_t{1});
  CHECK(object_at<ofd::PathObject>(page, 0, 0) != nullptr);

  // A page block's Boundary travels with each of its layers as the implicit clip.
  REQUIRE(page.layers[1].clip.has_value());
  CHECK_EQ(page.layers[1].clip->x, 5.0f);
  CHECK_EQ(page.layers[1].clip->y, 6.0f);
  CHECK_EQ(page.layers[1].clip->w, 100.0f);
  CHECK_EQ(page.layers[1].clip->h, 200.0f);
  REQUIRE(page.layers[1].objects.size() == std::size_t{1});
  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 1, 0);
  REQUIRE(text != nullptr);
  CHECK_EQ(text->id, std::string("3"));
  REQUIRE(text->codes.size() == std::size_t{1});
  CHECK_EQ(text->codes[0].text, std::string("in block"));

  CHECK(!page.layers[2].clip.has_value());
  REQUIRE(page.layers[2].objects.size() == std::size_t{1});
  const ofd::ImageObject* image = object_at<ofd::ImageObject>(page, 2, 0);
  REQUIRE(image != nullptr);
  CHECK_EQ(image->resource_id, std::string("9"));
}

TEST(content_collects_objects_nested_inside_a_layer_pageblock) {
  // CT_Layer extends CT_PageBlock, so a layer holds page blocks the same way a page block does:
  // the objects in them are the layer's objects, in document order. A walk that only reads the
  // layer's ascending objects throws away everything a generator grouped -- which is most of a
  // page in some files.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  // One layer, not one per block: a block only groups.
  REQUIRE(page.layers.size() == std::size_t{1});
  REQUIRE(page.layers[0].objects.size() == std::size_t{5});
  const ofd::TextObject* first = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(first != nullptr);
  CHECK_EQ(first->id, std::string("2"));
  const ofd::ImageObject* grouped = object_at<ofd::ImageObject>(page, 0, 1);
  REQUIRE(grouped != nullptr);
  CHECK_EQ(grouped->id, std::string("4"));
  const ofd::PathObject* deep = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(deep != nullptr);
  CHECK_EQ(deep->id, std::string("6"));
  const ofd::TextObject* after = object_at<ofd::TextObject>(page, 0, 3);
  REQUIRE(after != nullptr);
  CHECK_EQ(after->id, std::string("7"));
  const ofd::ImageObject* sibling = object_at<ofd::ImageObject>(page, 0, 4);
  REQUIRE(sibling != nullptr);
  CHECK_EQ(sibling->id, std::string("8"));
  // A block inside a layer clips nothing: CT_PageBlock carries no Boundary in the schema, and
  // the objects it groups paint where their own coordinates put them.
  CHECK(!page.layers[0].clip.has_value());
}

// CT_DrawParam carries a FillColor and a StrokeColor, and a layer that names one gives those
// colours to the objects in it. A stamp is written this way: the ring, the star and the curved text
// all take the red the layer's draw parameter names, and a reader that only reads the width paints
// the text black.
TEST(content_text_takes_the_colour_of_the_layer_draw_param) {
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(
      res_doc,
      "<ofd:DrawParams><ofd:DrawParam ID=\"2\"><ofd:FillColor Value=\"255 0 0\"/></ofd:DrawParam>"
      "<ofd:DrawParam ID=\"3\"><ofd:FillColor Value=\"0 128 0\"/></ofd:DrawParam>"
      "</ofd:DrawParams>");
  REQUIRE(res_root);
  const ofd::ResourceSet resources = ofd::parse_resources(res_root);

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer ID=\"1\" DrawParam=\"2\">"
      "<ofd:TextObject ID=\"2\" Font=\"1\" Size=\"7\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">a</ofd:TextCode></ofd:TextObject>"
      // Its own FillColor beats the layer's draw parameter.
      "<ofd:TextObject ID=\"3\" Font=\"1\" Size=\"7\" FillColor=\"0 0 255\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">b</ofd:TextCode></ofd:TextObject>"
      // Its own draw parameter beats the layer's, and a `Color` element is a fill too.
      "<ofd:TextObject ID=\"4\" Font=\"1\" Size=\"7\" DrawParam=\"3\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">c</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root, resources);
  const ofd::TextObject* inherited = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(inherited != nullptr);
  CHECK_EQ(ofd::to_bgra(inherited->fill.color), 0xFFFF0000u);

  const ofd::TextObject* own_colour = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(own_colour != nullptr);
  CHECK_EQ(ofd::to_bgra(own_colour->fill.color), 0xFF0000FFu);

  const ofd::TextObject* own_param = object_at<ofd::TextObject>(page, 0, 2);
  REQUIRE(own_param != nullptr);
  CHECK_EQ(ofd::to_bgra(own_param->fill.color), 0xFF008000u);
}

// A draw parameter can stand on another one: `Relative` names the base, and whatever the parameter
// itself leaves out comes from it. The base itself may stand on a third.
TEST(content_draw_param_relative_supplies_what_is_unset) {
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(
      res_doc,
      "<ofd:DrawParams>"
      "<ofd:DrawParam ID=\"1\"><ofd:FillColor Value=\"255 0 0\"/>"
      "<ofd:StrokeColor Value=\"0 0 255\"/></ofd:DrawParam>"
      "<ofd:DrawParam ID=\"2\" Relative=\"1\" LineWidth=\"2\"/>"
      "<ofd:DrawParam ID=\"3\" Relative=\"2\"><ofd:StrokeColor Value=\"0 255 0\"/></ofd:DrawParam>"
      // A cycle must not spin: the lookups all answer, and nothing is found.
      "<ofd:DrawParam ID=\"4\" Relative=\"5\"/><ofd:DrawParam ID=\"5\" Relative=\"4\"/>"
      "</ofd:DrawParams>");
  REQUIRE(res_root);
  const ofd::ResourceSet resources = ofd::parse_resources(res_root);

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root, resources);

  // Layer 1 names a parameter with no colours of its own: the base's red and blue answer.
  const ofd::TextObject* inherited = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(inherited != nullptr);
  CHECK_EQ(ofd::to_bgra(inherited->fill.color), 0xFFFF0000u);

  // The path takes both colours through the chain, the one its own parameter sets winning.
  const ofd::PathObject* path = object_at<ofd::PathObject>(page, 1, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->stroke.has_value());
  CHECK_EQ(ofd::to_bgra(path->stroke->color), 0xFF00FF00u);

  // Two parameters that stand on each other find nothing, and the text stays black.
  const ofd::TextObject* cycle = object_at<ofd::TextObject>(page, 2, 0);
  REQUIRE(cycle != nullptr);
  CHECK_EQ(ofd::to_bgra(cycle->fill.color), 0xFF000000u);
}

// A path with no stroke colour of its own takes the draw parameter's, which is what the schema's
// `Relative` and the layer attribute are for. Its fill is a different matter: CT_Path's `Fill`
// defaults to false, so a path that writes neither a fill colour nor the flag is the pen stroke it
// looks like -- the rings of a stamp -- and only a path that asks to be filled takes the fill.
TEST(content_path_takes_its_colours_from_the_draw_param) {
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(
      res_doc,
      "<ofd:DrawParams><ofd:DrawParam ID=\"2\">"
      "<ofd:FillColor Value=\"255 0 0\"/><ofd:StrokeColor Value=\"0 0 255\"/>"
      "</ofd:DrawParam></ofd:DrawParams>");
  REQUIRE(res_root);
  const ofd::ResourceSet resources = ofd::parse_resources(res_root);

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer ID=\"1\" DrawParam=\"2\">"
      "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\" Fill=\"true\"/>"
      "<ofd:PathObject ID=\"4\" Data=\"M 0 0 L 1 1\" Stroke=\"false\" Fill=\"true\"/>"
      "<ofd:PathObject ID=\"5\" Data=\"M 0 0 L 1 1\" FillColor=\"0 255 0\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root, resources);

  // A plain path: stroked with the parameter's blue, and not filled, because it never asked to be.
  const ofd::PathObject* plain = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(plain != nullptr);
  REQUIRE(plain->stroke.has_value());
  CHECK_EQ(ofd::to_bgra(plain->stroke->color), 0xFF0000FFu);
  CHECK(!plain->fill.has_value());

  // `Fill="true"`: the parameter's red is the fill.
  const ofd::PathObject* asked = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(asked != nullptr);
  REQUIRE(asked->fill.has_value());
  CHECK_EQ(ofd::to_bgra(asked->fill->color), 0xFFFF0000u);
  REQUIRE(asked->stroke.has_value());

  // `Stroke="false"` takes the inherited stroke away; the fill stays.
  const ofd::PathObject* unstroked = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(unstroked != nullptr);
  CHECK(!unstroked->stroke.has_value());
  REQUIRE(unstroked->fill.has_value());

  // A fill colour with no `Fill="true"` is not a fill: 表35 makes the flag the switch, so the
  // object keeps the parameter's pen and paints no fill at all.
  const ofd::PathObject* own_fill = object_at<ofd::PathObject>(page, 0, 3);
  REQUIRE(own_fill != nullptr);
  CHECK(!own_fill->fill.has_value());
  REQUIRE(own_fill->stroke.has_value());
  CHECK_EQ(ofd::to_bgra(own_fill->stroke->color), 0xFF0000FFu);
}

TEST(content_resolves_drawparam_reference) {
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(
      res_doc,
      "<ofd:DrawParams><ofd:DrawParam ID=\"10\" LineWidth=\"0.5\"/>"
      "<ofd:DrawParam ID=\"11\"/></ofd:DrawParams>");
  REQUIRE(res_root);
  const ofd::ResourceSet resources = ofd::parse_resources(res_root);

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" DrawParamID=\"10\" Data=\"M 0 0 L 1 1\"/>"
      // The object's own LineWidth wins over the referenced draw parameter.
      "<ofd:PathObject ID=\"2\" DrawParamID=\"10\" LineWidth=\"0.9\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"3\" DrawParamID=\"missing\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"4\" DrawParamID=\"11\" Data=\"M 0 0 L 1 1\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root, resources);
  REQUIRE(page.layers.size() == std::size_t{1});

  const ofd::PathObject* inherited = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(inherited != nullptr);
  CHECK_EQ(inherited->line_width_mm, 0.5f);

  const ofd::PathObject* own = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(own != nullptr);
  CHECK_EQ(own->line_width_mm, 0.9f);

  const ofd::PathObject* unknown = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(unknown != nullptr);
  CHECK_EQ(unknown->line_width_mm, 0.353f);

  // A draw parameter that declares no LineWidth of its own keeps the OFD default.
  const ofd::PathObject* bare_param = object_at<ofd::PathObject>(page, 0, 3);
  REQUIRE(bare_param != nullptr);
  CHECK_EQ(bare_param->line_width_mm, 0.353f);

  // Without the resource tables the reference cannot be resolved, so the default stays.
  const ofd::PageContent unresolved = ofd::parse_content(root);
  const ofd::PathObject* plain = object_at<ofd::PathObject>(unresolved, 0, 0);
  REQUIRE(plain != nullptr);
  CHECK_EQ(plain->line_width_mm, 0.353f);
}

// The schema puts the fill rule on the path as `Rule`, with `NonZero` as the default and
// `Even-Odd` the other value. A document that asks for even-odd and is filled nonzero has
// its holes filled in.
TEST(content_reads_the_even_odd_fill_rule) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Rule=\"Even-Odd\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"2\" Rule=\"NonZero\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::PathObject* even_odd = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(even_odd != nullptr);
  CHECK(even_odd->even_odd);

  const ofd::PathObject* non_zero = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(non_zero != nullptr);
  CHECK(!non_zero->even_odd);

  const ofd::PathObject* absent = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(absent != nullptr);
  CHECK(!absent->even_odd);
}

// `Weight` and `Italic` are CT_Text's own attributes -- 400 and false by default -- and a
// font resource carries `Bold`/`Italic` too. Both are what a bold or slanted run is made of.
TEST(content_reads_text_weight_and_italic) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"4\" Weight=\"700\" Italic=\"true\">"
      "<ofd:TextCode>a</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"4\"><ofd:TextCode>b</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* bold = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(bold != nullptr);
  CHECK_EQ(bold->weight, 700);
  CHECK(bold->italic);

  const ofd::TextObject* plain = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(plain != nullptr);
  CHECK_EQ(plain->weight, 400);
  CHECK(!plain->italic);
}

// `Visible="false"` is how a document hides an object it still carries -- a watermark, a
// text layer a generator left behind. Drawing it is worse than dropping it: the page shows
// something its author took out.
TEST(content_skips_objects_marked_invisible) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Visible=\"false\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"2\" Visible=\"true\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:TextObject ID=\"4\" Visible=\"false\" Font=\"10\" Size=\"4\">"
      "<ofd:TextCode>hidden</ofd:TextCode></ofd:TextObject>"
      "<ofd:ImageObject ID=\"5\" Visible=\"false\" ResourceID=\"7\" Boundary=\"0 0 1 1\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  REQUIRE(page.layers.size() == std::size_t{1});
  // Three objects: the invisible path, text and image are gone, and the two paths that do
  // not say are kept.
  REQUIRE(page.layers[0].objects.size() == std::size_t{2});
  const ofd::PathObject* first = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(first != nullptr);
  CHECK_EQ(first->id, std::string("2"));
}

// CT_GraphicUnit's `DrawParam` names a draw parameter by ID -- the standard's spelling, on
// a path or on the layer that holds it -- and `DrawParamID` is what some generators write
// instead. Both name the same table entry.
TEST(content_reads_the_standard_drawparam_attribute) {
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(
      res_doc,
      "<ofd:DrawParams><ofd:DrawParam ID=\"10\" LineWidth=\"0.7\"/>"
      "<ofd:DrawParam ID=\"11\" LineWidth=\"1.4\"/></ofd:DrawParams>");
  REQUIRE(res_root);
  const ofd::ResourceSet resources = ofd::parse_resources(res_root);

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      // The layer's draw parameter reaches the paths that name none of their own.
      "<ofd:Layer DrawParam=\"10\">"
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"2\" DrawParam=\"11\" Data=\"M 0 0 L 1 1\"/>"
      "<ofd:PathObject ID=\"3\" LineWidth=\"0.2\" Data=\"M 0 0 L 1 1\"/>"
      // A write-protected generator spells it DrawParamID.
      "<ofd:PathObject ID=\"4\" DrawParamID=\"11\" Data=\"M 0 0 L 1 1\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root, resources);
  REQUIRE(page.layers.size() == std::size_t{1});

  const ofd::PathObject* from_layer = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(from_layer != nullptr);
  CHECK_EQ(from_layer->line_width_mm, 0.7f);

  const ofd::PathObject* own = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(own != nullptr);
  CHECK_EQ(own->line_width_mm, 1.4f);

  const ofd::PathObject* own_width = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(own_width != nullptr);
  CHECK_EQ(own_width->line_width_mm, 0.2f);

  const ofd::PathObject* legacy = object_at<ofd::PathObject>(page, 0, 3);
  REQUIRE(legacy != nullptr);
  CHECK_EQ(legacy->line_width_mm, 1.4f);
}

// CT_Color carries an `Alpha` of its own, separate from the object's: a stroke written
// `<ofd:StrokeColor Value="0 0 0" Alpha="0"/>` is invisible, and a page that relied on that
// would show a line the document took out.
TEST(content_reads_a_colour_alpha) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\" Stroke=\"true\" Data=\"M 0 0 L 1 1\">"
      "<ofd:FillColor Value=\"0 0 0\" Alpha=\"0\"/>"
      "<ofd:StrokeColor Value=\"1 0 0\" Alpha=\"128\"/>"
      "</ofd:PathObject>"
      "<ofd:PathObject ID=\"2\" Stroke=\"true\" Data=\"M 0 0 L 1 1\">"
      "<ofd:StrokeColor Value=\"1 0 0\"/>"
      "</ofd:PathObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::PathObject* faded = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(faded != nullptr);
  REQUIRE(faded->fill.has_value());
  CHECK_EQ(faded->fill->color.alpha, 0.0f);
  REQUIRE(faded->stroke.has_value());
  CHECK(std::abs(faded->stroke->color.alpha - 128.0f / 255.0f) < 1e-4f);

  const ofd::PathObject* opaque = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(opaque != nullptr);
  REQUIRE(opaque->stroke.has_value());
  CHECK_EQ(opaque->stroke->color.alpha, 1.0f);
}

// CT_Color's `AxialShd`: a linear ramp in the object's own frame. The first stop is also the
// paint's solid fallback, so a renderer that cannot draw the ramp still paints the object.
TEST(content_parses_an_axial_gradient) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"4\">"
      "<ofd:FillColor><ofd:AxialShd Extend=\"3\" StartPoint=\"1 2\" EndPoint=\"30 40\">"
      "<ofd:Segment Position=\"0\"><ofd:Color Value=\"100 192 171\"/></ofd:Segment>"
      "<ofd:Segment Position=\"1\"><ofd:Color Value=\"0 140 207\"/></ofd:Segment>"
      "</ofd:AxialShd></ofd:FillColor>"
      "<ofd:TextCode>ab</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(text != nullptr);
  REQUIRE(text->fill.gradient.has_value());
  const ofd::Gradient& gradient = *text->fill.gradient;
  CHECK(gradient.kind == ofd::Gradient::Kind::Axial);
  CHECK_EQ(gradient.start_x, 1.0f);
  CHECK_EQ(gradient.start_y, 2.0f);
  CHECK_EQ(gradient.end_x, 30.0f);
  CHECK_EQ(gradient.end_y, 40.0f);
  CHECK_EQ(gradient.extend, 3);
  REQUIRE(gradient.stops.size() == std::size_t{2});
  CHECK_EQ(gradient.stops[0].position, 0.0f);
  CHECK(gradient.stops[0].color.kind == ofd::Color::Kind::Rgb);
  // The colours are 8-bit components, as the invoice writes them.
  CHECK(std::abs(gradient.stops[0].color.c[0] - 100.0f / 255.0f) < 1e-4f);
  CHECK(std::abs(gradient.stops[1].color.c[2] - 207.0f / 255.0f) < 1e-4f);
  // The fallback colour is the first stop's.
  CHECK(std::abs(text->fill.color.c[0] - 100.0f / 255.0f) < 1e-4f);
}

TEST(content_parses_a_radial_gradient) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\" Data=\"M 0 0 L 1 1\">"
      "<ofd:FillColor><ofd:RadialShd Extend=\"2\" StartPoint=\"5 5\" EndPoint=\"5 5\" "
      "EndRadius=\"7\">"
      "<ofd:Segment Position=\"0\"><ofd:Color Value=\"247 197 150\"/></ofd:Segment>"
      "<ofd:Segment Position=\"1\"><ofd:Color Value=\"231 31 24\"/></ofd:Segment>"
      "</ofd:RadialShd></ofd:FillColor>"
      "</ofd:PathObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::PathObject* path = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->fill.has_value());
  REQUIRE(path->fill->gradient.has_value());
  const ofd::Gradient& gradient = *path->fill->gradient;
  CHECK(gradient.kind == ofd::Gradient::Kind::Radial);
  CHECK_EQ(gradient.end_radius, 7.0f);
  CHECK_EQ(gradient.start_radius, 0.0f);
  CHECK_EQ(gradient.extend, 2);
  CHECK(gradient.stops.size() == std::size_t{2});
}

// A gradient this build cannot draw -- a Gouraud mesh, say -- leaves the paint as the plain
// colour the element does not have: the object is dropped from the fill rather than painted
// with a ramp nobody asked for. A gradient with one usable stop is the same case.
TEST(content_drops_a_gradient_it_cannot_read) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::PathObject* one_stop = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(one_stop != nullptr);
  CHECK(!one_stop->fill.has_value());

  const ofd::PathObject* bad_point = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(bad_point != nullptr);
  CHECK(!bad_point->fill.has_value());
}

// An object can be cut down to a shape of its own: `ofd:Clips` holds a path per `ofd:Clip`, and
// the drawn result is the object's paint inside that path. The tree marker on a timeline is a
// square clipped to a circle, and the arrow at the end of it a square clipped to a triangle.
TEST(content_parses_object_clips) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\" Data=\"M 0 0 L 10.722 0 L 10.722 7.803 L 0 7.803\">"
      "<ofd:FillColor Value=\"0 140 207\"/>"
      "<ofd:Clips>"
      "<ofd:Clip><ofd:Area CTM=\"0.3528 0 0 0.3528 0 0\">"
      "<ofd:Path Boundary=\"0 0 10.722 7.803\" Rule=\"Even-Odd\" CTM=\"2 0 0 2 1 1\">"
      "<ofd:AbbreviatedData>M 0 7.803 L 10.722 3.902 L 0 0 C</ofd:AbbreviatedData>"
      "</ofd:Path></ofd:Area></ofd:Clip>"
      // 8.4 lets an area be a text object: the region is the outline of its glyphs.
      "<ofd:Clip><ofd:Area><ofd:Text Boundary=\"0 0 1 1\" Font=\"9\" Size=\"1\">"
      "<ofd:TextCode X=\"0\" Y=\"1\">A</ofd:TextCode></ofd:Text></ofd:Area></ofd:Clip>"
      "</ofd:Clips>"
      "</ofd:PathObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::PathObject* path = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->clips.size() == std::size_t{2});
  const ofd::ClipArea& area = path->clips.front();
  REQUIRE(area.paths.size() == std::size_t{1});
  CHECK_EQ(area.paths.front().data, std::string("M 0 7.803 L 10.722 3.902 L 0 0 C"));
  CHECK_EQ(area.paths.front().boundary.w, 10.722f);
  CHECK_EQ(area.paths.front().boundary.h, 7.803f);
  CHECK(area.paths.front().even_odd);
  REQUIRE(area.paths.front().area_ctm.has_value());
  CHECK_EQ(area.paths.front().area_ctm->a, 0.3528f);

  // The second clip is the one written as text: its area kept as the run of glyphs it names.
  const ofd::ClipArea& text_clip = path->clips[1];
  CHECK(text_clip.paths.empty());
  REQUIRE(text_clip.texts.size() == std::size_t{1});
  CHECK_EQ(text_clip.texts.front().font_id, std::string("9"));
  REQUIRE(text_clip.texts.front().codes.size() == std::size_t{1});
  CHECK_EQ(text_clip.texts.front().codes.front().text, std::string("A"));
}

// The same clip written the way GB/T 33190 writes it, and the way the documents in the wild carry
// it: the area holds a `PathObject`, not a bare `Path`. Reading only `Path` left every such clip
// unrecognised, so the object painted whole -- a timeline marker that should have been cut to a
// circle came out a square, and a seal's paper covered the page it was stamped on.
TEST(content_parses_object_clips_written_as_path_objects) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Fill=\"true\">"
      "<ofd:FillColor Value=\"0 140 207\"/>"
      "<ofd:AbbreviatedData>M 0 0 L 10 0 L 10 10 L 0 10 C</ofd:AbbreviatedData>"
      "<ofd:Clips><ofd:Clip><ofd:Area>"
      "<ofd:PathObject ID=\"2\" Boundary=\"0 0 80 34\" LineWidth=\"0\">"
      "<ofd:AbbreviatedData>M 40 3 B 51.8 3 61.6 10.5 61.6 17 C</ofd:AbbreviatedData>"
      "</ofd:PathObject></ofd:Area></ofd:Clip></ofd:Clips>"
      "</ofd:PathObject></ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::PathObject* path = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->clips.size() == std::size_t{1});
  REQUIRE(path->clips.front().paths.size() == std::size_t{1});
  CHECK_EQ(path->clips.front().paths.front().data,
           std::string("M 40 3 B 51.8 3 61.6 10.5 61.6 17 C"));
  CHECK_EQ(path->clips.front().paths.front().boundary.w, 80.0f);
  CHECK_EQ(path->clips.front().paths.front().boundary.h, 34.0f);
}

// A vertical label says so on the object: `ReadDirection="1"` sets its characters one per row
// down the page, and `CharDirection` (0/90/180/270, clockwise) turns each character on its row.
// Neither was read at all, so a document's vertical title came out as one horizontal line, over
// whatever sat beside it.
TEST(content_parses_a_hollow_text_object) {
  // CT_Text's `Fill` defaults to true and `Stroke` to false, so hollow letters are the one case a
  // document has to spell out: `Stroke="true" Fill="false"` with a pen width and a pen colour.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* hollow = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(hollow != nullptr);
  CHECK(!hollow->fill_on);
  CHECK(hollow->stroke_on);
  CHECK_EQ(hollow->line_width_mm, 0.35f);
  CHECK_EQ(hollow->stroke.color.alpha, 1.0f);

  // A text object that says nothing is filled and not stroked -- the CT_Text defaults.
  const ofd::TextObject* solid = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(solid != nullptr);
  CHECK(solid->fill_on);
  CHECK(!solid->stroke_on);

  const ofd::TextObject* colourless = object_at<ofd::TextObject>(page, 0, 2);
  REQUIRE(colourless != nullptr);
  CHECK(colourless->stroke_on);
  CHECK_EQ(colourless->stroke.color.alpha, 0.0f);
}

TEST(content_reads_the_pen_a_hollow_text_is_stroked_with) {
  // 表 34 gives every 图元 the same pen: `Cap`, `Join`, `MiterLimit`, `DashPattern` and
  // `DashOffset` on the object, then the draw parameter it names, then the OFD default. A hollow
  // title was drawn with the width and colour alone, so a document's dashed or beveled outline
  // came out solid and square.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::ResourceSet resources = [] {
    pugi::xml_document res;
    const pugi::xml_node res_root = parse_res_root(
        res,
        "<ofd:DrawParams>"
        "<ofd:DrawParam ID=\"3\" Cap=\"Square\" Join=\"Round\" MiterLimit=\"3\" "
        "DashPattern=\"2 4\" DashOffset=\"0.2\"/>"
        "</ofd:DrawParams>");
    return ofd::parse_resources(res_root);
  }();

  const ofd::PageContent page = ofd::parse_content(root, resources);
  const ofd::TextObject* own = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(own != nullptr);
  CHECK(own->cap == ofd::CapStyle::Round);
  CHECK(own->join == ofd::JoinStyle::Bevel);
  CHECK_EQ(own->miter_limit, 2.5f);
  CHECK_EQ(own->dash_pattern, std::string("1 2"));
  CHECK_EQ(own->dash_offset_mm, 0.5f);

  // Nothing on the object itself: the pen is the draw parameter's.
  const ofd::TextObject* inherited = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(inherited != nullptr);
  CHECK(inherited->cap == ofd::CapStyle::Square);
  CHECK(inherited->join == ofd::JoinStyle::Round);
  CHECK_EQ(inherited->miter_limit, 3.0f);
  CHECK_EQ(inherited->dash_pattern, std::string("2 4"));
  CHECK_EQ(inherited->dash_offset_mm, 0.2f);
}

TEST(content_parses_an_image_mask) {
  // `ImageMask` names the 二值图 that cuts the picture out (表 43): a resource of its own, to be
  // read out of the package like the picture is, and empty when the object has no mask.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:ImageObject ID=\"1\" ResourceID=\"301\" ImageMask=\"302\" Boundary=\"0 0 10 10\"/>"
      "<ofd:ImageObject ID=\"2\" ResourceID=\"301\" Boundary=\"0 0 10 10\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::ImageObject* masked = object_at<ofd::ImageObject>(page, 0, 0);
  REQUIRE(masked != nullptr);
  CHECK_EQ(masked->resource_id, std::string("301"));
  CHECK_EQ(masked->mask_id, std::string("302"));

  const ofd::ImageObject* plain = object_at<ofd::ImageObject>(page, 0, 1);
  REQUIRE(plain != nullptr);
  CHECK(plain->mask_id.empty());
}

TEST(content_tells_a_written_boundary_from_a_missing_one) {
  // A Boundary of zero sits on an object the document gave no area to; a missing Boundary is one
  // it gave no origin instead. Both arrive as the same four numbers, so the parse records which
  // of the two it read.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"3\" Boundary=\"110 191 30 5\">"
      "<ofd:TextCode X=\"0\" Y=\"2.58\">a</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"3\">"
      "<ofd:TextCode X=\"0\" Y=\"2.58\">b</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"3\" Font=\"10\" Size=\"3\" Boundary=\"15 191 0 0\">"
      "<ofd:TextCode X=\"0\" Y=\"2.58\">c</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* written = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(written != nullptr);
  CHECK(written->has_boundary);
  CHECK_EQ(written->boundary.x, 110.0f);
  CHECK_EQ(written->boundary.h, 5.0f);

  const ofd::TextObject* missing = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(missing != nullptr);
  CHECK(!missing->has_boundary);

  const ofd::TextObject* empty = object_at<ofd::TextObject>(page, 0, 2);
  REQUIRE(empty != nullptr);
  CHECK(empty->has_boundary);
  CHECK_EQ(empty->boundary.w, 0.0f);
}

TEST(content_parses_read_and_char_direction) {
  // 表 47: 阅读方向是顺时针角度, 0/90/180/270 -- 90 竖排向下, 180 从右往左, 270 从下往上. The
  // common generators also write `1` for the 90 case, which is read as what it plainly means.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* degrees = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(degrees != nullptr);
  CHECK_EQ(degrees->read_direction, 90);
  CHECK_EQ(degrees->char_direction, 0);

  const ofd::TextObject* alias = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(alias != nullptr);
  CHECK_EQ(alias->read_direction, 90);
  CHECK_EQ(alias->char_direction, 90);

  const ofd::TextObject* right_to_left = object_at<ofd::TextObject>(page, 0, 2);
  REQUIRE(right_to_left != nullptr);
  CHECK_EQ(right_to_left->read_direction, 180);

  const ofd::TextObject* bottom_to_top = object_at<ofd::TextObject>(page, 0, 3);
  REQUIRE(bottom_to_top != nullptr);
  CHECK_EQ(bottom_to_top->read_direction, 270);

  const ofd::TextObject* horizontal = object_at<ofd::TextObject>(page, 0, 4);
  REQUIRE(horizontal != nullptr);
  CHECK_EQ(horizontal->read_direction, 0);
  CHECK_EQ(horizontal->char_direction, 0);
}

// Colour components may be written as hex instead of decimal: `#ee #20 #25` is 238, 32, 37 on the
// 8-bit scale, and `#0` is 0. Read as an unknown colour, every one of them fell back to black --
// which turned a document's red seal-red title, and the rule under it, black.
TEST(content_textcode_decodes_the_escapes_the_standard_writes) {
  // 表 45: a character outside the XML encoding's range -- and a space, which the standard also
  // asks to be escaped -- is written as a backslash and four hexadecimal digits. Read literally,
  // every such document shows the reader its escape instead of its text.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"4\">\\00B7\\4E2D\\0020OK</ofd:TextCode>"
      "</ofd:TextObject>"
      // A backslash that is not followed by four hexadecimal digits is text, as it always was.
      "<ofd:TextObject ID=\"2\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"4\">a\\b\\12x</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* escaped = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(escaped != nullptr);
  REQUIRE(escaped->codes.size() == std::size_t{1});
  CHECK_EQ(escaped->codes[0].text, std::string("\xC2\xB7\xE4\xB8\xAD OK"));

  const ofd::TextObject* literal = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(literal != nullptr);
  REQUIRE(literal->codes.size() == std::size_t{1});
  CHECK_EQ(literal->codes[0].text, std::string("a\\b\\12x"));
}

TEST(content_parses_hex_component_colours) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* red = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(red != nullptr);
  CHECK(std::abs(red->fill.color.c[0] - 238.0f / 255.0f) < 1e-4f);
  CHECK(std::abs(red->fill.color.c[1] - 32.0f / 255.0f) < 1e-4f);
  CHECK(std::abs(red->fill.color.c[2] - 37.0f / 255.0f) < 1e-4f);

  const ofd::TextObject* black = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(black != nullptr);
  CHECK_EQ(black->fill.color.c[0], 0.0f);
  CHECK_EQ(black->fill.color.c[2], 0.0f);

  // The whole-colour hex forms and decimal lists still read as they did.
  const ofd::TextObject* whole = object_at<ofd::TextObject>(page, 0, 2);
  REQUIRE(whole != nullptr);
  CHECK_EQ(whole->fill.color.c[0], 1.0f);
  CHECK_EQ(whole->fill.color.c[1], 0.0f);

  const ofd::TextObject* decimal = object_at<ofd::TextObject>(page, 0, 3);
  REQUIRE(decimal != nullptr);
  CHECK_EQ(decimal->fill.color.c[0], 1.0f);
  CHECK_EQ(decimal->fill.color.c[1], 0.0f);
}

// `HScale` is how far the glyphs are squeezed horizontally; the advances stay what the document
// wrote, which is what sets a title's characters apart on a narrower face.
TEST(content_reads_text_hscale) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"4\" HScale=\"0.64\">"
      "<ofd:TextCode>a</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"10\" Size=\"4\">"
      "<ofd:TextCode>b</ofd:TextCode></ofd:TextObject>"
      "<ofd:TextObject ID=\"3\" Font=\"10\" Size=\"4\" HScale=\"0\">"
      "<ofd:TextCode>c</ofd:TextCode></ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* squeezed = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(squeezed != nullptr);
  CHECK(std::abs(squeezed->hscale - 0.64f) < 1e-5f);
  const ofd::TextObject* plain = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(plain != nullptr);
  CHECK_EQ(plain->hscale, 1.0f);
  // A zero would collapse the run: it keeps the default.
  const ofd::TextObject* zero = object_at<ofd::TextObject>(page, 0, 2);
  REQUIRE(zero != nullptr);
  CHECK_EQ(zero->hscale, 1.0f);
}

TEST(content_rejects_wrong_root) {
  // A Res document is a resource document, never a page.
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(res_doc, "<ofd:Fonts/>");
  REQUIRE(res_root);
  CHECK(throws<ofd::ContentError>([&res_root] { (void)ofd::parse_content(res_root); }));

  // An empty node has no root at all.
  CHECK(throws<ofd::ContentError>([] { (void)ofd::parse_content(pugi::xml_node()); }));

  // A Page element outside the OFD namespace is not an OFD page, whatever its local name.
  pugi::xml_document doc;
  const std::string_view foreign_page =
      "<Page><ofd:Layer xmlns:ofd=\"http://www.ofdspec.org/2016\"/></Page>";
  REQUIRE(ofd::xml::load(doc, as_bytes(foreign_page), nullptr));
  const pugi::xml_node foreign = ofd::xml::child(doc, std::string_view(), "Page");
  REQUIRE(foreign);
  CHECK(throws<ofd::ContentError>([&foreign] { (void)ofd::parse_content(foreign); }));
}

TEST(content_bounds_container_nesting) {
  // Container elements are walked through, and a hostile document can nest them without
  // limit (pugixml's parser has none either). The walk bounds how far it descends instead
  // of recursing once per wrapper and overflowing the stack.
  const std::string layer = "<ofd:Layer ID=\"1\">"
                            "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\"/>"
                            "</ofd:Layer>";
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(doc, wrapped_in_containers(100, layer));
  REQUIRE(root);
  CHECK(ofd::parse_content(root).layers.empty());

  // The bound is far past any real document: eight wrappers still reach their layer.
  pugi::xml_document shallow_doc;
  const pugi::xml_node shallow = parse_page_root(shallow_doc, wrapped_in_containers(8, layer));
  REQUIRE(shallow);
  const ofd::PageContent page = ofd::parse_content(shallow);
  REQUIRE(page.layers.size() == std::size_t{1});
  REQUIRE(page.layers[0].objects.size() == std::size_t{1});
  CHECK(object_at<ofd::PathObject>(page, 0, 0) != nullptr);
}

TEST(content_tolerates_unknown_objects) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer ID=\"1\">"
      // A CompositeObject is an object of the layer, not a container of it: its nested path
      // belongs to the group, which places and clips it, and must not join the layer.'  '
      "<ofd:CompositeObject ID=\"20\" Boundary=\"0 0 10 10\">"
      "<ofd:PathObject ID=\"21\" Data=\"M 1 1 L 2 2\"/>"
      "</ofd:CompositeObject>"
      "<ofd:TextObject ID=\"22\" Font=\"1\" Size=\"4\" Unknown=\"ignored\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">kept</ofd:TextCode>"
      "</ofd:TextObject>"
      "<ofd:UnknownObject ID=\"23\"/>"
      "<ofd:PathObject ID=\"24\" Data=\"M 5 5 L 6 6\"/>"
      "<ofd:PathObject ID=\"25\" Data=\"M 7 7\" Unsupported=\"x\">"
      "<ofd:NotAPart Of=\"anything\"/>"
      "</ofd:PathObject>"
      "</ofd:Layer>"
      // An unknown container is walked through, so a layer wrapped in one is not lost.
      "<ofd:FutureWrapper><ofd:Layer ID=\"2\">"
      "<ofd:ImageObject ID=\"26\" ResourceID=\"7\" Boundary=\"0 0 2 2\"/>"
      "</ofd:Layer></ofd:FutureWrapper>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  REQUIRE(page.layers.size() == std::size_t{2});
  REQUIRE(page.layers[0].objects.size() == std::size_t{4});
  // The group is the layer's first object, and the path is the group's own -- not the layer's.
  const std::shared_ptr<ofd::CompositeObject>* composite =
      std::get_if<std::shared_ptr<ofd::CompositeObject>>(&page.layers[0].objects[0]);
  REQUIRE(composite != nullptr);
  CHECK_EQ((*composite)->id, std::string("20"));
  REQUIRE((*composite)->objects.size() == std::size_t{1});
  const ofd::PathObject* grouped = std::get_if<ofd::PathObject>(&(*composite)->objects[0]);
  REQUIRE(grouped != nullptr);
  CHECK_EQ(grouped->id, std::string("21"));

  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(text != nullptr);
  CHECK_EQ(text->id, std::string("22"));
  const ofd::PathObject* first_path = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(first_path != nullptr);
  CHECK_EQ(first_path->id, std::string("24"));
  const ofd::PathObject* second_path = object_at<ofd::PathObject>(page, 0, 3);
  REQUIRE(second_path != nullptr);
  CHECK_EQ(second_path->id, std::string("25"));

  REQUIRE(page.layers[1].objects.size() == std::size_t{1});
  const ofd::ImageObject* wrapped = object_at<ofd::ImageObject>(page, 1, 0);
  REQUIRE(wrapped != nullptr);
  CHECK_EQ(wrapped->resource_id, std::string("7"));
}

TEST(content_parses_object_boundary) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Boundary=\"36 30 82.5 5.8\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"4\">text</ofd:TextCode>"
      "</ofd:TextObject>"
      "<ofd:PathObject ID=\"2\" Boundary=\"57.5 97.8 5 5\" Data=\"M 0 0 L 1 1\"/>"
      // A Boundary whose pieces are not four numbers places nothing extra.
      "<ofd:TextObject ID=\"3\" Boundary=\"1 2 3\">"
      "<ofd:TextCode X=\"0\" Y=\"0\">bare</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(text != nullptr);
  CHECK_EQ(text->boundary.x, 36.0f);
  CHECK_EQ(text->boundary.y, 30.0f);
  CHECK_EQ(text->boundary.w, 82.5f);
  CHECK_EQ(text->boundary.h, 5.8f);

  const ofd::PathObject* path = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(path != nullptr);
  CHECK_EQ(path->boundary.x, 57.5f);
  CHECK_EQ(path->boundary.y, 97.8f);
  CHECK_EQ(path->boundary.w, 5.0f);
  CHECK_EQ(path->boundary.h, 5.0f);

  const ofd::TextObject* bare = object_at<ofd::TextObject>(page, 0, 2);
  REQUIRE(bare != nullptr);
  CHECK_EQ(bare->boundary.x, 0.0f);
  CHECK_EQ(bare->boundary.y, 0.0f);
}

TEST(content_reads_abbreviated_data_element) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::PathObject* element = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(element != nullptr);
  CHECK_EQ(element->data, std::string("M 0 0.2 L 73 0.2"));

  const ofd::PathObject* attribute = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(attribute != nullptr);
  CHECK_EQ(attribute->data, std::string("M 1 1 L 2 2"));
}

TEST(content_reads_colour_child_elements) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      // A real document writes a paint as a child element with its ColorSpace reference.
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\">"
      "<ofd:FillColor Value=\"0.1 0.2 0.3\" ColorSpace=\"7\"/>"
      "<ofd:StrokeColor Value=\"0 1 0\" ColorSpace=\"7\"/>"
      "</ofd:PathObject>"
      // Fill=\"false\" switches the element form off just as it does the attribute form.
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::PathObject* painted = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(painted != nullptr);
  REQUIRE(painted->fill.has_value());
  CHECK(painted->fill->color.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(painted->fill->color.c[0], 0.1f);
  CHECK_EQ(painted->fill->color.c[1], 0.2f);
  CHECK_EQ(painted->fill->color.c[2], 0.3f);
  REQUIRE(painted->stroke.has_value());
  CHECK_EQ(painted->stroke->color.c[1], 1.0f);

  const ofd::PathObject* not_filled = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(not_filled != nullptr);
  CHECK(!not_filled->fill.has_value());

  const ofd::TextObject* fill_element = object_at<ofd::TextObject>(page, 0, 2);
  REQUIRE(fill_element != nullptr);
  CHECK(fill_element->fill.color.kind == ofd::Color::Kind::Gray);
  CHECK_EQ(fill_element->fill.color.c[0], 0.25f);

  const ofd::TextObject* color_element = object_at<ofd::TextObject>(page, 0, 3);
  REQUIRE(color_element != nullptr);
  CHECK(color_element->fill.color.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(color_element->fill.color.c[0], 0.5f);
  CHECK_EQ(color_element->fill.color.c[1], 0.5f);
  CHECK_EQ(color_element->fill.color.c[2], 0.5f);
}

TEST(content_scales_eight_bit_colour_components) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      // The brown a real e-invoice sets its template in: 8-bit channels, not 0..1 fractions.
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::PathObject* brown = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(brown != nullptr);
  REQUIRE(brown->fill.has_value());
  CHECK(brown->fill->color.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(brown->fill->color.c[0], 156.0f / 255.0f);
  CHECK_EQ(brown->fill->color.c[1], 82.0f / 255.0f);
  CHECK_EQ(brown->fill->color.c[2], 35.0f / 255.0f);

  const ofd::PathObject* clamped = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(clamped != nullptr);
  REQUIRE(clamped->fill.has_value());
  CHECK_EQ(clamped->fill->color.c[0], 1.0f);
  CHECK_EQ(clamped->fill->color.c[1], 0.0f);
  CHECK_EQ(clamped->fill->color.c[2], 128.0f / 255.0f);

  const ofd::PathObject* fractional = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(fractional != nullptr);
  REQUIRE(fractional->fill.has_value());
  CHECK_EQ(fractional->fill->color.c[0], 1.0f);
  CHECK_EQ(fractional->fill->color.c[1], 0.5f);
  CHECK_EQ(fractional->fill->color.c[2], 0.0f);
}

TEST(content_expands_run_length_deltas) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      // `g <count> <value>` emits the value count times; everything else emits once.
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"0\" DeltaX=\"g 3 2.5 1.5\" DeltaY=\"0 4.5 4.5\">abcd</ofd:TextCode>"
      "</ofd:TextObject>"
      // A group missing its value, and one whose count is not a number, drop the list whole.
      "<ofd:TextObject ID=\"2\" Font=\"2\" Size=\"4\">"
      "<ofd:TextCode X=\"0\" Y=\"0\" DeltaX=\"g 2\">ab</ofd:TextCode>"
      "<ofd:TextCode X=\"0\" Y=\"0\" DeltaX=\"g x 1\">ab</ofd:TextCode>"
      "<ofd:TextCode X=\"0\" Y=\"0\" DeltaY=\"g 100001 1\">ab</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::TextObject* expanded = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(expanded != nullptr);
  REQUIRE(expanded->codes.size() == std::size_t{1});
  const ofd::TextCode& code = expanded->codes[0];
  REQUIRE(code.delta_x_mm.size() == std::size_t{4});
  CHECK_EQ(code.delta_x_mm[0], 2.5f);
  CHECK_EQ(code.delta_x_mm[1], 2.5f);
  CHECK_EQ(code.delta_x_mm[2], 2.5f);
  CHECK_EQ(code.delta_x_mm[3], 1.5f);
  REQUIRE(code.delta_y_mm.size() == std::size_t{3});
  CHECK_EQ(code.delta_y_mm[0], 0.0f);
  CHECK_EQ(code.delta_y_mm[1], 4.5f);
  CHECK_EQ(code.delta_y_mm[2], 4.5f);

  const ofd::TextObject* broken = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(broken != nullptr);
  REQUIRE(broken->codes.size() == std::size_t{3});
  CHECK(broken->codes[0].delta_x_mm.empty());
  CHECK(broken->codes[1].delta_x_mm.empty());
  CHECK(broken->codes[2].delta_y_mm.empty());
}

TEST(content_parses_template_references) {
  // `ofd:Template` is a direct child of the Page, beside `ofd:Content`, which is why this
  // document is built by hand rather than through the page fixture.
  const std::string text =
      std::string("<?xml version=\"1.0\" encoding=\"UTF-8\"?>") +
      "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
      "<ofd:Area><ofd:PhysicalBox>0 0 210 140</ofd:PhysicalBox></ofd:Area>"
      "<ofd:Template TemplateID=\"2\" ZOrder=\"Background\"/>"
      "<ofd:Template TemplateID=\"3\" ZOrder=\"Foreground\"/>"
      // An absent ZOrder is Background, the OFD default.
      "<ofd:Template TemplateID=\"4\"/>"
      // Body paints between the two, under the page's own body layers.
      "<ofd:Template TemplateID=\"5\" ZOrder=\"Body\"/>"
      // A reference with no TemplateID names nothing.
      "<ofd:Template ZOrder=\"Background\"/>"
      "<ofd:Content><ofd:Layer/></ofd:Content></ofd:Page>";
  pugi::xml_document doc;
  REQUIRE(ofd::xml::load(doc, as_bytes(text), nullptr));
  const pugi::xml_node root = ofd::xml::child(doc, ofd::xml::kOfdNs, "Page");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  REQUIRE(page.templates.size() == std::size_t{4});
  CHECK_EQ(page.templates[0].id, std::string("2"));
  CHECK(page.templates[0].order == ofd::PaintOrder::Background);
  CHECK_EQ(page.templates[1].id, std::string("3"));
  CHECK(page.templates[1].order == ofd::PaintOrder::Foreground);
  CHECK_EQ(page.templates[2].id, std::string("4"));
  CHECK(page.templates[2].order == ofd::PaintOrder::Background);
  CHECK_EQ(page.templates[3].id, std::string("5"));
  CHECK(page.templates[3].order == ofd::PaintOrder::Body);
}

TEST(content_keeps_the_spaces_around_a_text_code) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"10\" Size=\"4\">"
      "<ofd:TextCode> AI </ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(text != nullptr);
  REQUIRE(text->codes.size() == std::size_t{1});
  CHECK_EQ(text->codes[0].text, std::string(" AI "));
}

TEST(content_parses_the_glyphs_a_cgtransform_names) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(text != nullptr);
  REQUIRE(text->glyph_maps.size() == std::size_t{2});
  CHECK_EQ(text->glyph_maps[0].code_position, 0);
  CHECK_EQ(text->glyph_maps[0].code_count, 3);
  REQUIRE(text->glyph_maps[0].glyphs.size() == std::size_t{3});
  CHECK_EQ(text->glyph_maps[0].glyphs[0], std::uint16_t{9757});
  CHECK_EQ(text->glyph_maps[0].glyphs[2], std::uint16_t{3});
  CHECK_EQ(text->glyph_maps[1].code_position, 3);
  CHECK_EQ(text->glyph_maps[1].code_count, 2);
  REQUIRE(text->glyph_maps[1].glyphs.size() == std::size_t{2});
  CHECK_EQ(text->glyph_maps[1].glyphs[1], std::uint16_t{7});
}

TEST(content_cgtransform_defaults_and_glyph_counts) {
  // 表 48: `CodeCount` and `GlyphCount` are optional with a default of 1, and a ligature is written
  // as two codes and one glyph. An entry that omits `CodeCount` was dropped whole, so a document
  // that leans on the default lost the glyphs the layouter handed it.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"4\">"
      "<ofd:CGTransform CodePosition=\"0\"><ofd:Glyphs>7</ofd:Glyphs></ofd:CGTransform>"
      "<ofd:TextCode X=\"0\" Y=\"4\">ab</ofd:TextCode>"
      "</ofd:TextObject>"
      "<ofd:TextObject ID=\"2\" Font=\"2\" Size=\"4\">"
      "<ofd:CGTransform CodePosition=\"0\" CodeCount=\"2\" GlyphCount=\"1\">"
      "<ofd:Glyphs>42</ofd:Glyphs></ofd:CGTransform>"
      "<ofd:TextCode X=\"0\" Y=\"4\">fl</ofd:TextCode>"
      "</ofd:TextObject>"
      // `GlyphCount` that disagrees with the list is a description of an error: the alignment the
      // rest of the run depends on cannot be trusted, so the entry is dropped.
      "<ofd:TextObject ID=\"3\" Font=\"2\" Size=\"4\">"
      "<ofd:CGTransform CodePosition=\"0\" CodeCount=\"1\" GlyphCount=\"3\">"
      "<ofd:Glyphs>12 13</ofd:Glyphs></ofd:CGTransform>"
      "<ofd:TextCode X=\"0\" Y=\"4\">ab</ofd:TextCode>"
      "</ofd:TextObject>"
      "</ofd:Layer>");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::TextObject* concise = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(concise != nullptr);
  REQUIRE(concise->glyph_maps.size() == std::size_t{1});
  CHECK_EQ(concise->glyph_maps[0].code_count, 1);
  REQUIRE(concise->glyph_maps[0].glyphs.size() == std::size_t{1});
  CHECK_EQ(concise->glyph_maps[0].glyphs[0], std::uint16_t{7});

  const ofd::TextObject* ligature = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(ligature != nullptr);
  REQUIRE(ligature->glyph_maps.size() == std::size_t{1});
  CHECK_EQ(ligature->glyph_maps[0].code_count, 2);
  REQUIRE(ligature->glyph_maps[0].glyphs.size() == std::size_t{1});
  CHECK_EQ(ligature->glyph_maps[0].glyphs[0], std::uint16_t{42});

  const ofd::TextObject* inconsistent = object_at<ofd::TextObject>(page, 0, 2);
  REQUIRE(inconsistent != nullptr);
  CHECK(inconsistent->glyph_maps.empty());
}

TEST(content_cgtransform_belongs_to_the_textcode_it_precedes) {
  // 表 48 counts `CodePosition` “TextCode 中字符编码的起始位置”, and the schema groups each code's
  // transforms immediately before it. Read as offsets into the object's whole text, the second
  // code's entries landed past their own characters and every glyph index was thrown away.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(text != nullptr);
  REQUIRE(text->codes.size() == std::size_t{2});
  REQUIRE(text->glyph_maps.size() == std::size_t{2});
  CHECK_EQ(text->glyph_maps[0].code_index, 0);
  CHECK_EQ(text->glyph_maps[0].glyphs[0], std::uint16_t{11});
  CHECK_EQ(text->glyph_maps[1].code_index, 1);
  CHECK_EQ(text->glyph_maps[1].glyphs[0], std::uint16_t{21});
}

TEST(content_drops_a_cgtransform_it_cannot_read) {
  // A glyph list that is not a list of indices would put every later character on the wrong
  // glyph, so the entry is dropped whole and the run maps its characters instead.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(text != nullptr);
  CHECK(text->glyph_maps.empty());
}

TEST(content_page_area_with_an_origin_keeps_its_own_size) {
  // 表 2: ST_Box is "x y w h". A box at (10, 20) that is 210 by 297 mm is 210 by 297, not the
  // 200 by 277 its far corner arithmetic used to give.
  const std::string text =
      std::string("<?xml version=\"1.0\" encoding=\"UTF-8\"?>") +
      "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
      "<ofd:Area><ofd:PhysicalBox>10 20 210 297</ofd:PhysicalBox></ofd:Area>"
      "<ofd:Content><ofd:Layer/></ofd:Content></ofd:Page>";
  pugi::xml_document doc;
  REQUIRE(ofd::xml::load(doc, as_bytes(text), nullptr));
  const pugi::xml_node root = ofd::xml::child(doc, ofd::xml::kOfdNs, "Page");
  REQUIRE(root);

  const ofd::PageContent page = ofd::parse_content(root);
  CHECK_EQ(page.width_mm, 210.0f);
  CHECK_EQ(page.height_mm, 297.0f);
}

TEST(content_composite_draws_the_resource_the_standard_names) {
  // 表 49: the group's content is the CompositeGraphicUnit its ResourceID names, not inline
  // children.
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(
      res_doc,
      "<ofd:CompositeGraphicUnits><ofd:CompositeGraphicUnit ID=\"9\" Width=\"10\" Height=\"4\">"
      "<ofd:Content><ofd:TextObject ID=\"1\" Font=\"1\" Size=\"3\" Boundary=\"0 0 10 4\">"
      "<ofd:TextCode X=\"0\" Y=\"2\">A</ofd:TextCode></ofd:TextObject></ofd:Content>"
      "</ofd:CompositeGraphicUnit></ofd:CompositeGraphicUnits>");
  REQUIRE(res_root);
  const ofd::ResourceSet resources = ofd::parse_resources(res_root);

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc, "<ofd:Layer><ofd:CompositeObject ID=\"2\" ResourceID=\"9\" Boundary=\"0 0 10 4\"/>"
           "</ofd:Layer>");
  REQUIRE(root);
  const ofd::PageContent page = ofd::parse_content(root, resources);

  const auto* composite =
      object_at<std::shared_ptr<ofd::CompositeObject>>(page, 0, 0);
  REQUIRE(composite != nullptr);
  REQUIRE((*composite)->objects.size() == 1u);
  const auto* text = std::get_if<ofd::TextObject>(&(*composite)->objects[0]);
  REQUIRE(text != nullptr);
  CHECK_EQ(text->codes[0].text, std::string("A"));
}

TEST(content_paints_the_palette_colour_a_colour_space_declares) {
  // 表 25-27: Index selects a palette entry of the ColorSpace the colour names.
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(
      res_doc,
      "<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\">"
      "<ofd:Palette><ofd:CV>0 0 0</ofd:CV><ofd:CV>255 0 0</ofd:CV></ofd:Palette>"
      "</ofd:ColorSpace></ofd:ColorSpaces>");
  REQUIRE(res_root);
  const ofd::ResourceSet resources = ofd::parse_resources(res_root);

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer><ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\">"
      "<ofd:FillColor Index=\"1\" ColorSpace=\"5\"/></ofd:PathObject></ofd:Layer>");
  REQUIRE(root);
  const ofd::PageContent page = ofd::parse_content(root, resources);

  const ofd::PathObject* path = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->fill.has_value());
  CHECK(path->fill->color.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(path->fill->color.c[0], 1.0f);
  CHECK_EQ(path->fill->color.c[1], 0.0f);
  CHECK_EQ(path->fill->color.c[2], 0.0f);
}

TEST(content_distributes_gradient_stops_that_have_no_position) {
  // 8.3.4.2: two stops with no Position are 0 and 1.0; three are 0, 0.5, 1.0; a written position
  // stays where it was written.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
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
  REQUIRE(root);
  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::PathObject* two = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(two != nullptr);
  REQUIRE(two->fill.has_value());
  REQUIRE(two->fill->gradient.has_value());
  REQUIRE(two->fill->gradient->stops.size() == 2u);
  CHECK_EQ(two->fill->gradient->stops[0].position, 0.0f);
  CHECK_EQ(two->fill->gradient->stops[1].position, 1.0f);

  const ofd::PathObject* mid = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(mid != nullptr);
  REQUIRE(mid->fill.has_value());
  REQUIRE(mid->fill->gradient.has_value());
  REQUIRE(mid->fill->gradient->stops.size() == 3u);
  CHECK_EQ(mid->fill->gradient->stops[1].position, 0.2f);
  CHECK_EQ(mid->fill->gradient->stops[2].position, 1.0f);
}

TEST(content_reads_an_image_border_as_the_standard_writes_it) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer><ofd:ImageObject ID=\"1\" ResourceID=\"9\" Boundary=\"0 0 4 4\">"
      "<ofd:Border LineWidth=\"0.5\" HorizonalCornerRadius=\"1\" VerticalCornerRadius=\"2\">"
      "<ofd:BorderColor Value=\"255 0 0\"/></ofd:Border></ofd:ImageObject></ofd:Layer>");
  REQUIRE(root);
  const ofd::PageContent page = ofd::parse_content(root);

  const ofd::ImageObject* image = object_at<ofd::ImageObject>(page, 0, 0);
  REQUIRE(image != nullptr);
  REQUIRE(image->border.has_value());
  CHECK_EQ(image->border->line_width_mm, 0.5f);
  CHECK_EQ(image->border->horizonal_corner_radius, 1.0f);
  CHECK_EQ(image->border->vertical_corner_radius, 2.0f);
  REQUIRE(image->border->color.has_value());
  CHECK_EQ(image->border->color->color.c[0], 1.0f);
}

TEST(content_diagnostics_name_the_element_that_was_not_read) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc, "<ofd:Layer><ofd:TextObject ID=\"1\" Font=\"2\" Size=\"abc\">"
           "<ofd:TextCode X=\"0\" Y=\"0\">x</ofd:TextCode></ofd:TextObject></ofd:Layer>");
  REQUIRE(root);
  ofd::schema::Diagnostics diagnostics;
  (void)ofd::parse_content(root, ofd::ResourceSet{}, &diagnostics);
  CHECK_EQ(diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
  CHECK(diagnostics.entries().front().path.find("TextObject") != std::string::npos);
  CHECK(diagnostics.entries().front().path.find("Size") != std::string::npos);
}

TEST(content_page_area_falls_back_to_its_template_then_the_document) {
  // 表 12: a page that writes no Area uses its template page's; with neither, the size stays
  // unset and the layout falls back to the document's PageArea.
  const std::string page_text =
      std::string("<?xml version=\"1.0\" encoding=\"UTF-8\"?>") +
      "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
      "<ofd:Content><ofd:Layer/></ofd:Content></ofd:Page>";
  const std::string template_text =
      std::string("<?xml version=\"1.0\" encoding=\"UTF-8\"?>") +
      "<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
      "<ofd:Area><ofd:PhysicalBox>0 0 120 80</ofd:PhysicalBox></ofd:Area>"
      "<ofd:Content><ofd:Layer/></ofd:Content></ofd:Page>";
  pugi::xml_document page_doc;
  pugi::xml_document template_doc;
  REQUIRE(ofd::xml::load(page_doc, as_bytes(page_text), nullptr));
  REQUIRE(ofd::xml::load(template_doc, as_bytes(template_text), nullptr));
  ofd::PageContent page = ofd::parse_content(ofd::xml::child(page_doc, ofd::xml::kOfdNs, "Page"));
  const ofd::PageContent template_page =
      ofd::parse_content(ofd::xml::child(template_doc, ofd::xml::kOfdNs, "Page"));
  CHECK_EQ(page.width_mm, 0.0f);

  ofd::inherit_page_area(page, template_page);
  CHECK_EQ(page.width_mm, 120.0f);
  CHECK_EQ(page.height_mm, 80.0f);

  // An own area is never overridden.
  ofd::PageContent own = template_page;
  own.width_mm = 10.0f;
  own.height_mm = 20.0f;
  ofd::inherit_page_area(own, template_page);
  CHECK_EQ(own.width_mm, 10.0f);
  CHECK_EQ(own.height_mm, 20.0f);
}

TEST(content_palette_index_survives_an_unreadable_entry) {
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(
      res_doc,
      "<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\"><ofd:Palette>"
      "<ofd:CV>garbage</ofd:CV><ofd:CV>255 0 0</ofd:CV>"
      "</ofd:Palette></ofd:ColorSpace></ofd:ColorSpaces>");
  REQUIRE(res_root);
  const ofd::ResourceSet resources = ofd::parse_resources(res_root);

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer><ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\">"
      "<ofd:FillColor Index=\"1\" ColorSpace=\"5\"/></ofd:PathObject></ofd:Layer>");
  REQUIRE(root);
  const ofd::PageContent page = ofd::parse_content(root, resources);

  const ofd::PathObject* path = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->fill.has_value());
  CHECK_EQ(path->fill->color.c[0], 1.0f);
  CHECK_EQ(path->fill->color.c[2], 0.0f);
}

TEST(content_paints_a_hex_palette_entry_as_the_generator_wrote_it) {
  pugi::xml_document res_doc;
  const pugi::xml_node res_root = parse_res_root(
      res_doc,
      "<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\"><ofd:Palette>"
      "<ofd:CV>#ee #20 #25</ofd:CV></ofd:Palette></ofd:ColorSpace></ofd:ColorSpaces>");
  REQUIRE(res_root);
  const ofd::ResourceSet resources = ofd::parse_resources(res_root);

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer><ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" Fill=\"true\">"
      "<ofd:FillColor Index=\"0\" ColorSpace=\"5\"/></ofd:PathObject></ofd:Layer>");
  REQUIRE(root);
  const ofd::PageContent page = ofd::parse_content(root, resources);
  const ofd::PathObject* path = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(path != nullptr);
  REQUIRE(path->fill.has_value());
  CHECK(std::abs(path->fill->color.c[0] - 238.0f / 255.0f) < 1e-4f);
  CHECK(std::abs(path->fill->color.c[1] - 32.0f / 255.0f) < 1e-4f);
  CHECK(std::abs(path->fill->color.c[2] - 37.0f / 255.0f) < 1e-4f);
}

TEST(content_nested_page_block_without_boundary_keeps_the_outer_clip) {
  // A page block inside a page block inherits the clip its container states; only a block that
  // writes its own Boundary replaces it. Dropping the outer clip would paint a group's
  // content outside the group.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:PageBlock ID=\"2\" Boundary=\"5 6 100 200\">"
      "<ofd:PageBlock ID=\"3\"><ofd:Layer ID=\"4\">"
      "<ofd:PathObject ID=\"5\" Data=\"M 0 0 L 1 1\"/>"
      "</ofd:Layer></ofd:PageBlock></ofd:PageBlock>");
  REQUIRE(root);
  const ofd::PageContent page = ofd::parse_content(root);
  REQUIRE(page.layers.size() == 1u);
  REQUIRE(page.layers[0].clip.has_value());
  CHECK_EQ(page.layers[0].clip->x, 5.0f);
  CHECK_EQ(page.layers[0].clip->y, 6.0f);
  CHECK_EQ(page.layers[0].clip->w, 100.0f);
  CHECK_EQ(page.layers[0].clip->h, 200.0f);
}

TEST(content_bounds_the_pattern_in_colour_cycle) {
  // A colour may carry a pattern whose cell content is page objects, which carry colours again.
  // A hostile document can nest that without end, so the walk has to stop itself; the bound
  // records an Error rather than recursing until the stack runs out.
  std::string xml = "<ofd:Layer><ofd:TextObject ID=\"0\" Font=\"1\" Size=\"3\">";
  for (int level = 0; level < 100; ++level) {
    xml += "<ofd:FillColor><ofd:Pattern Width=\"1\" Height=\"1\"><ofd:CellContent>"
           "<ofd:TextObject Font=\"1\" Size=\"3\">";
  }
  xml += "<ofd:TextCode X=\"0\" Y=\"0\">x</ofd:TextCode>";
  for (int level = 0; level < 100; ++level) {
    xml += "</ofd:TextObject></ofd:CellContent></ofd:Pattern></ofd:FillColor>";
  }
  xml += "</ofd:TextObject></ofd:Layer>";

  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(doc, xml);
  REQUIRE(root);
  ofd::schema::Diagnostics diagnostics;
  const ofd::PageContent page = ofd::parse_content(root, ofd::ResourceSet{}, &diagnostics);
  CHECK(page.layers.size() == 1u);
  CHECK(diagnostics.count(ofd::schema::Diagnostic::Severity::Error) > 0u);
  CHECK(!diagnostics.entries().empty());
  CHECK(diagnostics.entries().front().message.find("nest") != std::string::npos);
}

TEST(content_keeps_a_written_boundary_it_could_not_read) {
  // A Boundary the document wrote says the unit has an area; a value this layer cannot read is
  // reported as a Warning, and the box stays empty. The flag stays set, so the layout pass drops
  // the unit -- a box with no size shows nothing -- instead of drawing it at the origin, which is
  // what a Boundary the file never wrote means.
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Boundary=\"garbage\" Data=\"M 0 0 L 10 10\"/>"
      "</ofd:Layer>");
  REQUIRE(root);

  ofd::schema::Diagnostics diagnostics;
  const ofd::PageContent page = ofd::parse_content(root, ofd::ResourceSet{}, &diagnostics);
  const ofd::PathObject* path = object_at<ofd::PathObject>(page, 0, 0);
  REQUIRE(path != nullptr);
  CHECK(path->has_boundary);
  CHECK_EQ(path->boundary.w, 0.0f);
  CHECK_EQ(path->boundary.h, 0.0f);
  CHECK_EQ(diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
}
