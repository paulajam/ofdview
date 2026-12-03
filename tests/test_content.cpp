#include "ofd_fixture.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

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
  CHECK(text->fill.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(text->fill.c[0], 1.0f);
  CHECK_EQ(text->fill.c[1], 0.0f);
  CHECK_EQ(text->fill.c[2], 0.0f);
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
  CHECK(bare->fill.kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(bare->fill.c[0], 0.0f);
  CHECK_EQ(bare->fill.alpha, 1.0f);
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

TEST(content_parses_path_object_data) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"7\" Data=\"M 10 20 L 30 40 C 1 2 3 4 5 6 Z\" LineWidth=\"0.8\" "
      "StrokeColor=\"#00FF00\" FillColor=\"0.1 0.2 0.3\" Cap=\"Round\" Join=\"Round\" "
      "DashPattern=\"1 2\"/>"
      // No usable LineWidth keeps the 0.353 mm default, Fill="false" turns the fill off
      // even though FillColor is still written, and a CMYK stroke is read as four
      // components.
      "<ofd:PathObject ID=\"8\" Data=\"M 0 0 L 1 1\" LineWidth=\"wide\" Fill=\"false\" "
      "FillColor=\"#FFFFFF\" StrokeColor=\"0 0 0 0\"/>"
      // The `#RGB` shorthand repeats each digit, so #0F0 is full green.
      "<ofd:PathObject ID=\"9\" Data=\"M 0 0 L 1 1\" FillColor=\"#0F0\"/>"
      // A non-finite component is not a colour this layer can use. std::from_chars reads
      // "nan" happily and a NaN component would survive any clamp, so the value as a whole
      // falls back to opaque black.
      "<ofd:PathObject ID=\"10\" Data=\"M 0 0 L 1 1\" FillColor=\"nan 0 0\"/>"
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
  CHECK(stroked->stroke->kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(stroked->stroke->c[0], 0.0f);
  CHECK_EQ(stroked->stroke->c[1], 1.0f);
  CHECK_EQ(stroked->stroke->c[2], 0.0f);
  REQUIRE(stroked->fill.has_value());
  CHECK(stroked->fill->kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(stroked->fill->c[0], 0.1f);
  CHECK_EQ(stroked->fill->c[1], 0.2f);
  CHECK_EQ(stroked->fill->c[2], 0.3f);
  CHECK_EQ(stroked->dash_pattern, std::string("1 2"));
  CHECK(stroked->cap_round);
  CHECK(stroked->join_round);
  CHECK(!stroked->ctm.has_value());

  const ofd::PathObject* not_filled = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(not_filled != nullptr);
  CHECK_EQ(not_filled->line_width_mm, 0.353f);
  CHECK(!not_filled->fill.has_value());
  REQUIRE(not_filled->stroke.has_value());
  CHECK(not_filled->stroke->kind == ofd::Color::Kind::Cmyk);
  CHECK_EQ(not_filled->stroke->c[0], 0.0f);
  CHECK_EQ(not_filled->stroke->c[3], 0.0f);
  CHECK(!not_filled->cap_round);
  CHECK(!not_filled->join_round);
  CHECK_EQ(not_filled->dash_pattern, std::string());

  const ofd::PathObject* shorthand = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(shorthand != nullptr);
  REQUIRE(shorthand->fill.has_value());
  CHECK(shorthand->fill->kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(shorthand->fill->c[0], 0.0f);
  CHECK_EQ(shorthand->fill->c[1], 1.0f);
  CHECK_EQ(shorthand->fill->c[2], 0.0f);

  const ofd::PathObject* not_a_number = object_at<ofd::PathObject>(page, 0, 3);
  REQUIRE(not_a_number != nullptr);
  REQUIRE(not_a_number->fill.has_value());
  CHECK(not_a_number->fill->kind == ofd::Color::Kind::Rgb);
  CHECK_EQ(not_a_number->fill->c[0], 0.0f);
  CHECK_EQ(not_a_number->fill->c[1], 0.0f);
  CHECK_EQ(not_a_number->fill->c[2], 0.0f);
  CHECK_EQ(not_a_number->fill->alpha, 1.0f);
}

TEST(content_reads_a_one_component_colour_as_gray) {
  pugi::xml_document doc;
  const pugi::xml_node root = parse_page_root(
      doc,
      "<ofd:Layer>"
      "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\" FillColor=\"0.5\"/>"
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
  CHECK(path->fill->kind == ofd::Color::Kind::Gray);
  CHECK_EQ(path->fill->c[0], 0.5f);

  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 1);
  REQUIRE(text != nullptr);
  CHECK(text->fill.kind == ofd::Color::Kind::Gray);
  CHECK_EQ(text->fill.c[0], 0.25f);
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
      // A CompositeObject is skipped whole: its nested path must not join the layer that
      // owns it, and it must not swallow its siblings either.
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
  REQUIRE(page.layers[0].objects.size() == std::size_t{3});
  const ofd::TextObject* text = object_at<ofd::TextObject>(page, 0, 0);
  REQUIRE(text != nullptr);
  CHECK_EQ(text->id, std::string("22"));
  const ofd::PathObject* first_path = object_at<ofd::PathObject>(page, 0, 1);
  REQUIRE(first_path != nullptr);
  CHECK_EQ(first_path->id, std::string("24"));
  const ofd::PathObject* second_path = object_at<ofd::PathObject>(page, 0, 2);
  REQUIRE(second_path != nullptr);
  CHECK_EQ(second_path->id, std::string("25"));
  // Nothing from the CompositeObject came through.
  CHECK(object_at<ofd::PathObject>(page, 0, 0) == nullptr);

  REQUIRE(page.layers[1].objects.size() == std::size_t{1});
  const ofd::ImageObject* wrapped = object_at<ofd::ImageObject>(page, 1, 0);
  REQUIRE(wrapped != nullptr);
  CHECK_EQ(wrapped->resource_id, std::string("7"));
}
