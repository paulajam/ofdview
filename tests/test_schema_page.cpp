#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"
#include "ofd/xml.hpp"
#include "ofd_fixture.hpp"
#include "test_framework.hpp"

namespace {

struct Fixture {
  pugi::xml_document doc;
  ofd::schema::Diagnostics diagnostics;
  ofd::schema::Ctx ctx{ofd::xml::kOfdNs, &diagnostics, "Page/Content/Layer"};
  pugi::xml_node node;

  explicit Fixture(std::string_view xml) {
    ofd::xml::load(doc, ofd::test::as_bytes(xml), nullptr);
    node = doc.first_child();
  }
};

constexpr std::string_view kNs = "xmlns:ofd=\"http://www.ofdspec.org/2016\"";

// `inner` wrapped in `levels` nested OFD containers, the shape a hostile document takes when it
// tries to make a parser recurse once per wrapper. Each wrapper declares the OFD namespace itself,
// so the walk has to bound the descent rather than let `xml`'s 256-ancestor namespace lookup stop
// it.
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

TEST(schema_page_color_reads_value_and_alpha) {
  Fixture f(std::string("<ofd:FillColor ") + std::string(kNs) + " Value=\"156 82 35\" Alpha=\"128\"/>");
  const ofd::schema::CT_Color color = ofd::schema::read_color(f.ctx, f.node);
  REQUIRE(color.value.has_value());
  CHECK_EQ(color.value->size(), 3u);
  CHECK_EQ((*color.value)[0], 156.0f);
  CHECK_EQ((*color.value)[1], 82.0f);
  CHECK_EQ((*color.value)[2], 35.0f);
  CHECK_EQ(color.alpha, 128);
  CHECK(!color.index.has_value());
  CHECK(f.diagnostics.empty());
}

TEST(schema_page_color_reads_a_palette_index) {
  Fixture f(std::string("<ofd:FillColor ") + std::string(kNs) + " Index=\"3\" ColorSpace=\"5\"/>");
  const ofd::schema::CT_Color color = ofd::schema::read_color(f.ctx, f.node);
  REQUIRE(color.index.has_value());
  CHECK_EQ(*color.index, 3);
  REQUIRE(color.color_space.has_value());
  CHECK_EQ(*color.color_space, std::string("5"));
  CHECK(!color.value.has_value());
}

TEST(schema_page_color_reads_an_axial_gradient_with_stops) {
  Fixture f(std::string("<ofd:FillColor ") + std::string(kNs) +
            "><ofd:AxialShd StartPoint=\"0 0\" EndPoint=\"10 0\" Extend=\"1\">"
            "<ofd:Segment Position=\"0\"><ofd:Color Value=\"255 0 0\"/></ofd:Segment>"
            "<ofd:Segment><ofd:Color Value=\"0 0 255\"/></ofd:Segment>"
            "</ofd:AxialShd></ofd:FillColor>");
  const ofd::schema::CT_Color color = ofd::schema::read_color(f.ctx, f.node);
  REQUIRE(color.axial.has_value());
  const ofd::schema::CT_AxialShd& axial = *color.axial;
  CHECK_EQ(axial.stops.size(), 2u);
  REQUIRE(axial.stops[0].position.has_value());
  CHECK_EQ(*axial.stops[0].position, 0.0f);
  // An absent Position stays absent: distributing it is the resolver's job (8.3.4.2).
  CHECK(!axial.stops[1].position.has_value());
  REQUIRE(axial.stops[0].color.value.has_value());
  CHECK_EQ((*axial.stops[0].color.value)[0], 255.0f);
  CHECK_EQ(axial.start_point.x, 0.0f);
  CHECK_EQ(axial.end_point.x, 10.0f);
  REQUIRE(axial.extend.has_value());
  CHECK_EQ(*axial.extend, 1);
}

TEST(schema_page_color_reads_a_radial_gradient_radius) {
  Fixture f(std::string("<ofd:FillColor ") + std::string(kNs) +
            "><ofd:RadialShd StartPoint=\"1 2\" EndPoint=\"3 4\" StartRadius=\"1.5\""
            " EndRadius=\"6.5\" Eccentricity=\"0.5\" Angle=\"30\">"
            "<ofd:Segment><ofd:Color Value=\"255 255 255\"/></ofd:Segment>"
            "<ofd:Segment><ofd:Color Value=\"0 0 0\"/></ofd:Segment>"
            "</ofd:RadialShd></ofd:FillColor>");
  const ofd::schema::CT_Color color = ofd::schema::read_color(f.ctx, f.node);
  REQUIRE(color.radial.has_value());
  CHECK_EQ(color.radial->start_radius, 1.5f);
  CHECK_EQ(color.radial->end_radius, 6.5f);
  CHECK_EQ(color.radial->eccentricity, 0.5f);
  CHECK_EQ(color.radial->angle, 30.0f);
  CHECK_EQ(color.radial->stops.size(), 2u);
}

TEST(schema_page_color_drops_a_gradient_with_one_stop) {
  Fixture f(std::string("<ofd:FillColor ") + std::string(kNs) +
            "><ofd:AxialShd StartPoint=\"0 0\" EndPoint=\"1 0\">"
            "<ofd:Segment><ofd:Color Value=\"255 0 0\"/></ofd:Segment>"
            "</ofd:AxialShd></ofd:FillColor>");
  const ofd::schema::CT_Color color = ofd::schema::read_color(f.ctx, f.node);
  CHECK(!color.axial.has_value());
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
}

TEST(schema_page_color_takes_an_attribute_spelling_as_legacy) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) + " FillColor=\"255 0 0\"/>");
  const std::optional<ofd::schema::CT_Color> color =
      ofd::schema::read_color_child(f.ctx, f.node, "FillColor");
  REQUIRE(color.has_value());
  REQUIRE(color->value.has_value());
  CHECK_EQ((*color->value)[0], 255.0f);
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy), 1u);
}

TEST(schema_page_color_element_wins_over_a_missing_attribute) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) +
            "><ofd:StrokeColor Value=\"0 0 0\" Alpha=\"0\"/></ofd:PathObject>");
  const std::optional<ofd::schema::CT_Color> color =
      ofd::schema::read_color_child(f.ctx, f.node, "StrokeColor");
  REQUIRE(color.has_value());
  CHECK_EQ(color->alpha, 0);
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy), 0u);
}

TEST(schema_page_graphic_unit_reads_every_pen_field) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) +
            " Boundary=\"1 2 3 4\" Name=\"n\" Visible=\"false\" CTM=\"1 0 0 1 5 5\""
            " DrawParam=\"9\" LineWidth=\"0.9\" Cap=\"Round\" Join=\"Bevel\" MiterLimit=\"7\""
            " DashOffset=\"1\" DashPattern=\"2 3\" Alpha=\"10\"/>");
  const ofd::schema::CT_GraphicUnit unit = ofd::schema::read_graphic_unit(f.ctx, f.node);
  CHECK_EQ(unit.boundary.x, 1.0f);
  CHECK_EQ(unit.boundary.h, 4.0f);
  REQUIRE(unit.name.has_value());
  CHECK_EQ(*unit.name, std::string("n"));
  CHECK_EQ(unit.visible, false);
  REQUIRE(unit.ctm.has_value());
  CHECK_EQ(unit.ctm->e, 5.0f);
  REQUIRE(unit.draw_param.has_value());
  CHECK_EQ(*unit.draw_param, std::string("9"));
  CHECK_EQ(unit.line_width.value_or(0.0f), 0.9f);
  CHECK(unit.cap == ofd::CapStyle::Round);
  CHECK(unit.join == ofd::JoinStyle::Bevel);
  CHECK_EQ(unit.miter_limit.value_or(0.0f), 7.0f);
  CHECK_EQ(unit.dash_offset.value_or(-1.0f), 1.0f);
  REQUIRE(unit.dash_pattern.has_value());
  CHECK_EQ(unit.dash_pattern->size(), 2u);
  CHECK_EQ(unit.alpha, 10);
  CHECK(f.diagnostics.empty());
}

TEST(schema_page_graphic_unit_leaves_an_absent_pen_field_unset) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) + " Boundary=\"0 0 1 1\"/>");
  const ofd::schema::CT_GraphicUnit unit = ofd::schema::read_graphic_unit(f.ctx, f.node);
  CHECK(!unit.line_width.has_value());
  CHECK(!unit.cap.has_value());
  CHECK(!unit.join.has_value());
  CHECK(!unit.miter_limit.has_value());
  CHECK(!unit.dash_offset.has_value());
  CHECK(!unit.dash_pattern.has_value());
  CHECK_EQ(unit.alpha, 255);
  CHECK_EQ(unit.visible, true);
}

TEST(schema_page_graphic_unit_reads_drawparamid_as_legacy) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) +
            " Boundary=\"0 0 1 1\" DrawParamID=\"9\"/>");
  const ofd::schema::CT_GraphicUnit unit = ofd::schema::read_graphic_unit(f.ctx, f.node);
  REQUIRE(unit.draw_param.has_value());
  CHECK_EQ(*unit.draw_param, std::string("9"));
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy), 1u);
}

TEST(schema_page_graphic_unit_reports_an_unreadable_cap) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) + " Boundary=\"0 0 1 1\""
            " Cap=\"Triangle\"/>");
  const ofd::schema::CT_GraphicUnit unit = ofd::schema::read_graphic_unit(f.ctx, f.node);
  CHECK(!unit.cap.has_value());
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
}

TEST(schema_page_parses_text_object_with_codes_and_transforms) {
  Fixture f(std::string("<ofd:TextObject ") + std::string(kNs) +
            " ID=\"6\" Font=\"10\" Size=\"3.5\" Boundary=\"1 2 3 4\" Weight=\"700\""
            " Italic=\"true\" ReadDirection=\"1\" CharDirection=\"90\" HScale=\"0.8\""
            " Stroke=\"true\" Fill=\"false\">"
            "<ofd:CGTransform CodePosition=\"1\" CodeCount=\"3\" GlyphCount=\"1\">"
            "<ofd:Glyphs>511</ofd:Glyphs></ofd:CGTransform>"
            "<ofd:TextCode X=\"0\" Y=\"2.7\" DeltaX=\"1 2\">abc</ofd:TextCode>"
            "</ofd:TextObject>");
  const ofd::schema::TextObject text = ofd::schema::read_text_object(f.ctx, f.node);
  REQUIRE(text.id.has_value());
  CHECK_EQ(*text.id, std::string("6"));
  REQUIRE(text.font.has_value());
  CHECK_EQ(*text.font, std::string("10"));
  CHECK_EQ(text.size, 3.5f);
  CHECK(text.has_boundary);
  CHECK_EQ(text.boundary.w, 3.0f);
  CHECK_EQ(text.weight, 700);
  CHECK(text.italic);
  CHECK_EQ(text.read_direction, 1);
  CHECK_EQ(text.char_direction, 90);
  CHECK_EQ(text.hscale, 0.8f);
  CHECK_EQ(text.stroke.value_or(false), true);
  CHECK_EQ(text.fill.value_or(true), false);
  REQUIRE(text.transforms.size() == 1u);
  CHECK_EQ(text.transforms[0].glyphs.size(), 1u);
  CHECK_EQ(text.transforms[0].glyphs[0], 511);
  CHECK_EQ(text.transforms[0].code_index, 0);
  REQUIRE(text.codes.size() == 1u);
  CHECK_EQ(text.codes[0].text, std::string("abc"));
  REQUIRE(text.codes[0].delta_x.has_value());
  CHECK_EQ((*text.codes[0].delta_x)[1], 2.0f);
  CHECK(f.diagnostics.empty());
}

TEST(schema_page_parses_path_object_with_abbreviated_data) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) +
            " ID=\"7\" Boundary=\"0 0 5 5\" Fill=\"true\">"
            "<ofd:FillColor Value=\"0 128 0\"/>"
            "<ofd:AbbreviatedData>M 0 0 L 1 1</ofd:AbbreviatedData></ofd:PathObject>");
  const ofd::schema::PathObject path = ofd::schema::read_path_object(f.ctx, f.node);
  CHECK_EQ(path.abbreviated_data, std::string("M 0 0 L 1 1"));
  CHECK_EQ(path.fill.value_or(false), true);
  CHECK(!path.stroke.has_value());
  REQUIRE(path.fill_color.has_value());
  REQUIRE(path.fill_color->value.has_value());
  CHECK_EQ((*path.fill_color->value)[1], 128.0f);
  CHECK(f.diagnostics.empty());
}

// A written Boundary says the unit has an area even when its four numbers cannot be read: the
// schema keeps `has_boundary` set with a zero box, and the layout drops the unit rather than
// drawing it at the origin. The value it could not read is the one Warning the parse raises.
TEST(schema_page_reports_a_garbage_boundary_once) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) +
            " ID=\"1\" Boundary=\"garbage\">"
            "<ofd:AbbreviatedData>M 0 0 L 10 10</ofd:AbbreviatedData></ofd:PathObject>");
  const ofd::schema::PathObject path = ofd::schema::read_path_object(f.ctx, f.node);
  CHECK(path.has_boundary);
  CHECK_EQ(path.boundary.x, 0.0f);
  CHECK_EQ(path.boundary.y, 0.0f);
  CHECK_EQ(path.boundary.w, 0.0f);
  CHECK_EQ(path.boundary.h, 0.0f);
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
}

TEST(schema_page_path_reads_the_data_attribute_as_legacy) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) + " Data=\"M 0 0 L 1 1\"/>");
  const ofd::schema::PathObject path = ofd::schema::read_path_object(f.ctx, f.node);
  CHECK_EQ(path.abbreviated_data, std::string("M 0 0 L 1 1"));
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy), 1u);
}

TEST(schema_page_parses_image_object_with_border) {
  Fixture f(std::string("<ofd:ImageObject ") + std::string(kNs) +
            " ID=\"8\" Boundary=\"0 0 4 4\" ResourceID=\"3\" Substitution=\"4\" ImageMask=\"5\">"
            "<ofd:Border LineWidth=\"0.5\" HorizonalCornerRadius=\"1\">"
            "<ofd:BorderColor Value=\"255 0 0\"/></ofd:Border></ofd:ImageObject>");
  const ofd::schema::ImageObject image = ofd::schema::read_image_object(f.ctx, f.node);
  REQUIRE(image.resource_id.has_value());
  CHECK_EQ(*image.resource_id, std::string("3"));
  REQUIRE(image.substitution.has_value());
  CHECK_EQ(*image.substitution, std::string("4"));
  REQUIRE(image.image_mask.has_value());
  CHECK_EQ(*image.image_mask, std::string("5"));
  REQUIRE(image.border.has_value());
  CHECK_EQ(image.border->line_width, 0.5f);
  CHECK_EQ(image.border->horizonal_corner_radius, 1.0f);
  REQUIRE(image.border->color.has_value());
  REQUIRE(image.border->color->value.has_value());
  CHECK_EQ((*image.border->color->value)[0], 255.0f);
}

TEST(schema_page_reads_a_composite_inline_and_its_resource_id) {
  Fixture f(std::string("<ofd:CompositeObject ") + std::string(kNs) +
            " ID=\"9\" Boundary=\"0 0 10 10\" ResourceID=\"12\">"
            "<ofd:TextObject ID=\"2\" Font=\"1\" Size=\"3\" Boundary=\"0 0 5 5\">"
            "<ofd:TextCode X=\"0\" Y=\"2\">A</ofd:TextCode></ofd:TextObject>"
            "</ofd:CompositeObject>");
  const ofd::schema::CompositeObject composite =
      ofd::schema::read_composite_object(f.ctx, f.node);
  REQUIRE(composite.resource_id.has_value());
  CHECK_EQ(*composite.resource_id, std::string("12"));
  REQUIRE(composite.inline_objects.size() == 1u);
  CHECK(std::holds_alternative<ofd::schema::TextObject>(composite.inline_objects[0]));
}

TEST(schema_page_parses_clip_areas_as_pathobject_text_and_legacy_path) {
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) + " Boundary=\"0 0 9 9\">"
            "<ofd:Clips><ofd:Clip>"
            "<ofd:Area CTM=\"1 0 0 1 2 2\"><ofd:PathObject Boundary=\"0 0 5 5\""
            " Data=\"M 0 0 L 5 5\"/></ofd:Area>"
            "<ofd:Area><ofd:Text Font=\"1\" Size=\"3\" Boundary=\"0 0 5 5\">"
            "<ofd:TextCode X=\"0\" Y=\"2\">A</ofd:TextCode></ofd:Text></ofd:Area>"
            "</ofd:Clip></ofd:Clips></ofd:PathObject>");
  const ofd::schema::PathObject path = ofd::schema::read_path_object(f.ctx, f.node);
  REQUIRE(path.clips.size() == 1u);
  REQUIRE(path.clips[0].areas.size() == 2u);
  CHECK(std::holds_alternative<ofd::schema::PathObject>(path.clips[0].areas[0].content));
  CHECK(std::holds_alternative<ofd::schema::CT_Text>(path.clips[0].areas[1].content));
  REQUIRE(path.clips[0].areas[0].ctm.has_value());
  CHECK_EQ(path.clips[0].areas[0].ctm->e, 2.0f);
  // Two legacy spellings here: PathObject is the documents' spelling (the schema names it Path),
  // and the area's path writes its outline as Data.
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy), 2u);

  Fixture standard(std::string("<ofd:PathObject ") + std::string(kNs) + " Boundary=\"0 0 9 9\">"
                   "<ofd:Clips><ofd:Clip><ofd:Area><ofd:Path Boundary=\"0 0 5 5\""
                   " Data=\"M 0 0 L 5 5\"/></ofd:Area></ofd:Clip></ofd:Clips>"
                   "</ofd:PathObject>");
  const ofd::schema::PathObject path2 = ofd::schema::read_path_object(standard.ctx, standard.node);
  REQUIRE(path2.clips.size() == 1u);
  REQUIRE(path2.clips[0].areas.size() == 1u);
  CHECK(std::holds_alternative<ofd::schema::PathObject>(path2.clips[0].areas[0].content));
  CHECK_EQ(standard.diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy), 1u);
}

TEST(schema_page_layer_keeps_its_type_and_draw_param) {
  Fixture f(std::string("<ofd:Page ") + std::string(kNs) + "><ofd:Content>"
            "<ofd:Layer ID=\"1\" Type=\"Background\" DrawParam=\"2\">"
            "<ofd:PathObject ID=\"3\" Data=\"M 0 0 L 1 1\"/></ofd:Layer>"
            "</ofd:Content></ofd:Page>");
  const ofd::schema::Page page = ofd::schema::parse_page(f.ctx, f.node);
  REQUIRE(page.layers.size() == 1u);
  const ofd::schema::Layer& layer = page.layers[0];
  CHECK(layer.type == ofd::schema::LayerType::Background);
  REQUIRE(layer.id.has_value());
  CHECK_EQ(*layer.id, std::string("1"));
  REQUIRE(layer.draw_param.has_value());
  CHECK_EQ(*layer.draw_param, std::string("2"));
  REQUIRE(layer.objects.size() == 1u);
  CHECK(!layer.block_boundary.has_value());
}

TEST(schema_page_parses_nested_page_blocks) {
  Fixture f(std::string("<ofd:Layer ") + std::string(kNs) + ">"
            "<ofd:PageBlock ID=\"3\"><ofd:PageBlock ID=\"4\">"
            "<ofd:PathObject ID=\"5\" Data=\"M 0 0 L 1 1\"/></ofd:PageBlock>"
            "</ofd:PageBlock></ofd:Layer>");
  const ofd::schema::PageBlock block = ofd::schema::read_page_block(f.ctx, f.node.first_child());
  REQUIRE(block.objects.size() == 1u);
  const auto* inner = std::get_if<std::shared_ptr<ofd::schema::PageBlock>>(&block.objects[0]);
  REQUIRE(inner != nullptr);
  REQUIRE((*inner)->objects.size() == 1u);
  const auto* path =
      std::get_if<ofd::schema::PathObject>(&(*inner)->objects[0]);
  REQUIRE(path != nullptr);
  REQUIRE(path->id.has_value());
  CHECK_EQ(*path->id, std::string("5"));
}

TEST(schema_page_reads_page_area_as_x_y_w_h) {
  Fixture f(std::string("<ofd:Page ") + std::string(kNs) + "><ofd:Area>"
            "<ofd:PhysicalBox>10 20 100 50</ofd:PhysicalBox>"
            "<ofd:ContentBox>0 0 1 1</ofd:ContentBox></ofd:Area></ofd:Page>");
  const ofd::schema::Page page = ofd::schema::parse_page(f.ctx, f.node);
  REQUIRE(page.area.has_value());
  CHECK_EQ(page.area->physical_box.x, 10.0f);
  CHECK_EQ(page.area->physical_box.y, 20.0f);
  CHECK_EQ(page.area->physical_box.w, 100.0f);
  CHECK_EQ(page.area->physical_box.h, 50.0f);
  REQUIRE(page.area->content_box.has_value());
  CHECK_EQ(page.area->content_box->w, 1.0f);
}

TEST(schema_page_reads_template_references_and_zorder_body_as_legacy) {
  Fixture f(std::string("<ofd:Page ") + std::string(kNs) + ">"
            "<ofd:Template TemplateID=\"2\" ZOrder=\"Foreground\"/>"
            "<ofd:Template TemplateID=\"3\" ZOrder=\"Body\"/>"
            "<ofd:Template TemplateID=\"4\"/></ofd:Page>");
  const ofd::schema::Page page = ofd::schema::parse_page(f.ctx, f.node);
  REQUIRE(page.templates.size() == 3u);
  CHECK_EQ(page.templates[0].template_id, std::string("2"));
  CHECK(page.templates[0].z_order == ofd::schema::TemplateOrder::Foreground);
  CHECK(page.templates[1].z_order == ofd::schema::TemplateOrder::Body);
  CHECK(page.templates[2].z_order == ofd::schema::TemplateOrder::Background);
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy), 1u);
}

TEST(schema_page_rejects_a_root_that_is_not_a_page) {
  // A Res document is a resource document, never a page.
  Fixture res(std::string("<ofd:Res ") + std::string(kNs) + "/>");
  CHECK(ofd::test::throws<ofd::schema::SchemaError>(
      [&res] { (void)ofd::schema::parse_page(res.ctx, res.node); }));

  // An empty node has no root at all.
  CHECK(ofd::test::throws<ofd::schema::SchemaError>(
      [] { (void)ofd::schema::parse_page(ofd::schema::Ctx{}, pugi::xml_node()); }));

  // A Page element outside the OFD namespace is not an OFD page, whatever its local name.
  Fixture foreign(std::string("<Page><ofd:Layer ") + std::string(kNs) + "/></Page>");
  REQUIRE(foreign.node);
  CHECK(ofd::test::throws<ofd::schema::SchemaError>(
      [&foreign] { (void)ofd::schema::parse_page(foreign.ctx, foreign.node); }));
}

TEST(schema_page_tolerates_unknown_objects) {
  Fixture f(std::string("<ofd:Page ") + std::string(kNs) + "><ofd:Content>"
            "<ofd:Layer ID=\"1\">"
            // A CompositeObject is an object of the layer, not a container of it: its nested path
            // belongs to the group, which places and clips it, and must not join the layer.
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
            "</ofd:Layer></ofd:FutureWrapper>"
            "</ofd:Content></ofd:Page>");
  REQUIRE(f.node);

  const ofd::schema::Page page = ofd::schema::parse_page(f.ctx, f.node);

  REQUIRE(page.layers.size() == std::size_t{2});
  REQUIRE(page.layers[0].objects.size() == std::size_t{4});
  // The group is the layer's first object, and the path is the group's own -- not the layer's.
  const auto* composite =
      std::get_if<std::shared_ptr<ofd::schema::CompositeObject>>(&page.layers[0].objects[0]);
  REQUIRE(composite != nullptr);
  REQUIRE(*composite != nullptr);
  const ofd::schema::CompositeObject& group = **composite;
  REQUIRE(group.id.has_value());
  CHECK_EQ(*group.id, std::string("20"));
  REQUIRE(group.inline_objects.size() == std::size_t{1});
  const auto* grouped = std::get_if<ofd::schema::PathObject>(&group.inline_objects[0]);
  REQUIRE(grouped != nullptr);
  REQUIRE(grouped->id.has_value());
  CHECK_EQ(*grouped->id, std::string("21"));

  const auto* text = std::get_if<ofd::schema::TextObject>(&page.layers[0].objects[1]);
  REQUIRE(text != nullptr);
  REQUIRE(text->id.has_value());
  CHECK_EQ(*text->id, std::string("22"));
  const auto* first_path = std::get_if<ofd::schema::PathObject>(&page.layers[0].objects[2]);
  REQUIRE(first_path != nullptr);
  REQUIRE(first_path->id.has_value());
  CHECK_EQ(*first_path->id, std::string("24"));
  const auto* second_path = std::get_if<ofd::schema::PathObject>(&page.layers[0].objects[3]);
  REQUIRE(second_path != nullptr);
  REQUIRE(second_path->id.has_value());
  CHECK_EQ(*second_path->id, std::string("25"));

  REQUIRE(page.layers[1].objects.size() == std::size_t{1});
  const auto* wrapped = std::get_if<ofd::schema::ImageObject>(&page.layers[1].objects[0]);
  REQUIRE(wrapped != nullptr);
  REQUIRE(wrapped->resource_id.has_value());
  CHECK_EQ(*wrapped->resource_id, std::string("7"));
}

TEST(schema_page_bounds_container_nesting) {
  // Container elements are walked through, and a hostile document can nest them without limit
  // (pugixml's parser has none either). The walk bounds how far it descends instead of recursing
  // once per wrapper and overflowing the stack.
  const std::string layer = "<ofd:Layer ID=\"1\">"
                            "<ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\"/>"
                            "</ofd:Layer>";
  Fixture f(std::string("<ofd:Page ") + std::string(kNs) + "><ofd:Content>" +
            wrapped_in_containers(100, layer) + "</ofd:Content></ofd:Page>");
  REQUIRE(f.node);
  CHECK(ofd::schema::parse_page(f.ctx, f.node).layers.empty());

  // The bound is far past any real document: eight wrappers still reach their layer.
  const std::string shallow = std::string("<ofd:Page ") + std::string(kNs) + "><ofd:Content>" +
                              wrapped_in_containers(8, layer) + "</ofd:Content></ofd:Page>";
  Fixture shallow_fixture(shallow);
  REQUIRE(shallow_fixture.node);
  const ofd::schema::Page page =
      ofd::schema::parse_page(shallow_fixture.ctx, shallow_fixture.node);
  REQUIRE(page.layers.size() == std::size_t{1});
  REQUIRE(page.layers[0].objects.size() == std::size_t{1});
  CHECK(std::holds_alternative<ofd::schema::PathObject>(page.layers[0].objects[0]));
}

TEST(schema_page_bounds_the_pattern_in_colour_cycle) {
  // A colour may carry a pattern whose cell content is page objects, which carry colours again.
  // A hostile document can nest that without end, so the walk has to stop itself; the bound
  // records an Error rather than recursing until the stack runs out.
  std::string xml = std::string("<ofd:Page ") + std::string(kNs) + "><ofd:Content><ofd:Layer>"
                    "<ofd:TextObject ID=\"0\" Font=\"1\" Size=\"3\">";
  for (int level = 0; level < 100; ++level) {
    xml += "<ofd:FillColor><ofd:Pattern Width=\"1\" Height=\"1\"><ofd:CellContent>"
           "<ofd:TextObject Font=\"1\" Size=\"3\">";
  }
  xml += "<ofd:TextCode X=\"0\" Y=\"0\">x</ofd:TextCode>";
  for (int level = 0; level < 100; ++level) {
    xml += "</ofd:TextObject></ofd:CellContent></ofd:Pattern></ofd:FillColor>";
  }
  xml += "</ofd:TextObject></ofd:Layer></ofd:Content></ofd:Page>";

  Fixture f(xml);
  REQUIRE(f.node);
  const ofd::schema::Page page = ofd::schema::parse_page(f.ctx, f.node);
  CHECK(page.layers.size() == std::size_t{1});
  CHECK(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Error) > 0u);
  CHECK(!f.diagnostics.entries().empty());
  CHECK(f.diagnostics.entries().front().message.find("nest") != std::string::npos);
}

TEST(schema_page_parses_template_references) {
  // `ofd:Template` is a direct child of the Page, beside `ofd:Content`, which is why this document
  // is written out rather than assembled from the fixture's children.
  Fixture f(std::string("<ofd:Page ") + std::string(kNs) + ">"
            "<ofd:Area><ofd:PhysicalBox>0 0 210 140</ofd:PhysicalBox></ofd:Area>"
            "<ofd:Template TemplateID=\"2\" ZOrder=\"Background\"/>"
            "<ofd:Template TemplateID=\"3\" ZOrder=\"Foreground\"/>"
            // An absent ZOrder is Background, the OFD default.
            "<ofd:Template TemplateID=\"4\"/>"
            // Body paints between the two, under the page's own body layers.
            "<ofd:Template TemplateID=\"5\" ZOrder=\"Body\"/>"
            // A reference with no TemplateID names nothing.
            "<ofd:Template ZOrder=\"Background\"/>"
            "<ofd:Content><ofd:Layer/></ofd:Content></ofd:Page>");
  REQUIRE(f.node);

  const ofd::schema::Page page = ofd::schema::parse_page(f.ctx, f.node);

  REQUIRE(page.templates.size() == std::size_t{4});
  CHECK_EQ(page.templates[0].template_id, std::string("2"));
  CHECK(page.templates[0].z_order == ofd::schema::TemplateOrder::Background);
  CHECK_EQ(page.templates[1].template_id, std::string("3"));
  CHECK(page.templates[1].z_order == ofd::schema::TemplateOrder::Foreground);
  CHECK_EQ(page.templates[2].template_id, std::string("4"));
  CHECK(page.templates[2].z_order == ofd::schema::TemplateOrder::Background);
  CHECK_EQ(page.templates[3].template_id, std::string("5"));
  CHECK(page.templates[3].z_order == ofd::schema::TemplateOrder::Body);
}

TEST(schema_page_reads_an_image_border_as_the_standard_writes_it) {
  Fixture f(std::string("<ofd:ImageObject ") + std::string(kNs) +
            " ID=\"1\" ResourceID=\"9\" Boundary=\"0 0 4 4\">"
            "<ofd:Border LineWidth=\"0.5\" HorizonalCornerRadius=\"1\" VerticalCornerRadius=\"2\">"
            "<ofd:BorderColor Value=\"255 0 0\"/></ofd:Border></ofd:ImageObject>");
  REQUIRE(f.node);

  const ofd::schema::ImageObject image = ofd::schema::read_image_object(f.ctx, f.node);
  REQUIRE(image.border.has_value());
  CHECK_EQ(image.border->line_width, 0.5f);
  CHECK_EQ(image.border->horizonal_corner_radius, 1.0f);
  CHECK_EQ(image.border->vertical_corner_radius, 2.0f);
  REQUIRE(image.border->color.has_value());
  REQUIRE(image.border->color->value.has_value());
  CHECK_EQ((*image.border->color->value)[0], 255.0f);
}

TEST(schema_page_diagnostics_name_the_element_that_was_not_read) {
  Fixture f(std::string("<ofd:Page ") + std::string(kNs) + "><ofd:Content><ofd:Layer>"
            "<ofd:TextObject ID=\"1\" Font=\"2\" Size=\"abc\">"
            "<ofd:TextCode X=\"0\" Y=\"0\">x</ofd:TextCode></ofd:TextObject></ofd:Layer>"
            "</ofd:Content></ofd:Page>");
  REQUIRE(f.node);

  (void)ofd::schema::parse_page(f.ctx, f.node);
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
  CHECK(f.diagnostics.entries().front().path.find("TextObject") != std::string::npos);
  CHECK(f.diagnostics.entries().front().path.find("Size") != std::string::npos);
}

TEST(schema_page_rejects_every_malformed_cgtransform) {
  // 表 48: an entry the walk cannot read is dropped whole rather than shifting the glyphs after it
  // onto the wrong character. A glyph list that is not numbers would do that, and so does an entry
  // that names no character to start at. Neither shifts a laid-out run -- the run maps its
  // characters instead -- so the rejection is asserted where it happens. A negative `CodePosition`
  // is rejected silently (no diagnostic), while an absent one records an Error.
  Fixture f(std::string("<ofd:TextObject ") + std::string(kNs) + " ID=\"1\" Font=\"2\" Size=\"4\">"
            "<ofd:CGTransform CodePosition=\"0\" CodeCount=\"2\">"
            "<ofd:Glyphs>12 nope</ofd:Glyphs></ofd:CGTransform>"
            "<ofd:CGTransform CodePosition=\"-1\" CodeCount=\"2\">"
            "<ofd:Glyphs>12 13</ofd:Glyphs></ofd:CGTransform>"
            "<ofd:CGTransform CodeCount=\"2\">"
            "<ofd:Glyphs>12 13</ofd:Glyphs></ofd:CGTransform>"
            "<ofd:TextCode X=\"0\" Y=\"0\">ab</ofd:TextCode></ofd:TextObject>");
  REQUIRE(f.node);

  const ofd::schema::TextObject text = ofd::schema::read_text_object(f.ctx, f.node);
  REQUIRE(text.codes.size() == std::size_t{1});
  CHECK_EQ(text.codes[0].text, std::string("ab"));
  CHECK(text.transforms.empty());
  // One Warning for the glyph list; an Error only for the absent CodePosition -- the negative one
  // is silent.
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Error), 1u);
}

TEST(schema_page_keeps_unknown_objects_as_a_warning) {
  Fixture f(std::string("<ofd:Layer ") + std::string(kNs) + ">"
            "<ofd:UnknownObject/><ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\"/>"
            "</ofd:Layer>");
  const ofd::schema::PageBlock block = ofd::schema::read_page_block(f.ctx, f.node);
  REQUIRE(block.objects.size() == 1u);
  CHECK(std::holds_alternative<ofd::schema::PathObject>(block.objects[0]));
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
  CHECK(f.diagnostics.entries().front().path.find("UnknownObject") != std::string::npos);
}

TEST(schema_page_reads_the_pattern_a_colour_names) {
  Fixture f(std::string("<ofd:FillColor ") + std::string(kNs) +
            "><ofd:Pattern Width=\"4\" Height=\"2\" XStep=\"4\" YStep=\"2\">"
            "<ofd:CellContent><ofd:PathObject ID=\"1\" Data=\"M 0 0 L 1 1\"/></ofd:CellContent>"
            "</ofd:Pattern></ofd:FillColor>");
  const ofd::schema::CT_Color color = ofd::schema::read_color(f.ctx, f.node);
  REQUIRE(color.pattern.has_value());
  CHECK_EQ((*color.pattern)->width, 4.0f);
  CHECK_EQ((*color.pattern)->height, 2.0f);
  REQUIRE((*color.pattern)->cell_content != nullptr);
  CHECK_EQ((*color.pattern)->cell_content->objects.size(), 1u);
  CHECK(!color.is_solid());
}

TEST(schema_page_reads_every_enum_spelling_in_any_case) {
  // The removed readers compared with ascii_iequals, so a document that writes `round` or
  // `background` in another case painted what it asked for. These spellings must keep working.
  Fixture f(std::string("<ofd:PathObject ") + std::string(kNs) +
            " Boundary=\"0 0 1 1\" Cap=\"round\" Join=\"bevel\" Rule=\"even-odd\"/>");
  const ofd::schema::PathObject path = ofd::schema::read_path_object(f.ctx, f.node);
  CHECK(path.cap.value_or(ofd::CapStyle::Butt) == ofd::CapStyle::Round);
  CHECK(path.join.value_or(ofd::JoinStyle::Miter) == ofd::JoinStyle::Bevel);
  CHECK(path.rule == ofd::schema::FillRule::EvenOdd);

  Fixture page(std::string("<ofd:Page ") + std::string(kNs) + ">"
               "<ofd:Template TemplateID=\"2\" ZOrder=\"foreground\"/>"
               "<ofd:Content><ofd:Layer Type=\"background\"/></ofd:Content></ofd:Page>");
  const ofd::schema::Page parsed = ofd::schema::parse_page(page.ctx, page.node);
  REQUIRE(parsed.templates.size() == 1u);
  CHECK(parsed.templates[0].z_order == ofd::schema::TemplateOrder::Foreground);
  REQUIRE(parsed.layers.size() == 1u);
  CHECK(parsed.layers[0].type == ofd::schema::LayerType::Background);
}

TEST(schema_page_reports_an_absent_required_radial_end_radius) {
  // Page.xsd marks `EndRadius` required, so a document that leaves it out is not writing the
  // standard. Filling in 0 silently would hide a broken gradient; the Error names the attribute.
  Fixture f(std::string("<ofd:FillColor ") + std::string(kNs) +
            "><ofd:RadialShd StartPoint=\"0 0\" EndPoint=\"10 10\">"
            "<ofd:Segment Position=\"0\"><ofd:Color Value=\"255 0 0\"/></ofd:Segment>"
            "<ofd:Segment Position=\"1\"><ofd:Color Value=\"0 0 255\"/></ofd:Segment>"
            "</ofd:RadialShd></ofd:FillColor>");
  const ofd::schema::CT_Color color = ofd::schema::read_color(f.ctx, f.node);
  REQUIRE(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Error) == 1u);
  CHECK(f.diagnostics.entries().front().path.find("EndRadius") != std::string::npos);
  REQUIRE(color.radial.has_value());
  CHECK_EQ(color.radial->end_radius, 0.0f);
}

TEST(schema_page_reports_absent_gouraud_point_coordinates) {
  // `Point@X` and `Point@Y` are required. One point that writes neither is two Errors, and the
  // shading is still read with the coordinates at 0 rather than dropped.
  Fixture f(std::string("<ofd:FillColor ") + std::string(kNs) + "><ofd:GouraudShd>"
            "<ofd:Point X=\"0\" Y=\"0\"><ofd:Color Value=\"255 0 0\"/></ofd:Point>"
            "<ofd:Point><ofd:Color Value=\"0 255 0\"/></ofd:Point>"
            "<ofd:Point X=\"0\" Y=\"10\"><ofd:Color Value=\"0 0 255\"/></ofd:Point>"
            "</ofd:GouraudShd></ofd:FillColor>");
  const ofd::schema::CT_Color color = ofd::schema::read_color(f.ctx, f.node);
  REQUIRE(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Error) == 2u);
  CHECK(f.diagnostics.entries()[0].path.find("@X") != std::string::npos);
  CHECK(f.diagnostics.entries()[1].path.find("@Y") != std::string::npos);
  REQUIRE(color.gouraud.has_value());
  CHECK_EQ(color.gouraud->points.size(), 3u);
}

TEST(schema_page_reports_an_absent_required_vertices_per_row) {
  // `LaGourandShd@VerticesPerRow` is required: without it the grid the rows divide into is
  // undefined, so a document that leaves it out is reported rather than quietly read as 0.
  Fixture f(std::string("<ofd:FillColor ") + std::string(kNs) + "><ofd:LaGourandShd>"
            "<ofd:Point X=\"0\" Y=\"0\"><ofd:Color Value=\"255 0 0\"/></ofd:Point>"
            "<ofd:Point X=\"10\" Y=\"0\"><ofd:Color Value=\"0 255 0\"/></ofd:Point>"
            "<ofd:Point X=\"10\" Y=\"10\"><ofd:Color Value=\"0 0 255\"/></ofd:Point>"
            "<ofd:Point X=\"0\" Y=\"10\"><ofd:Color Value=\"0 0 0\"/></ofd:Point>"
            "</ofd:LaGourandShd></ofd:FillColor>");
  const ofd::schema::CT_Color color = ofd::schema::read_color(f.ctx, f.node);
  REQUIRE(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Error) == 1u);
  CHECK(f.diagnostics.entries().front().path.find("VerticesPerRow") != std::string::npos);
  REQUIRE(color.la_gouraud.has_value());
  CHECK_EQ(color.la_gouraud->vertices_per_row, 0);
}

TEST(schema_page_reads_the_cell_content_thumbnail) {
  // Page.xsd puts `Thumbnail` on the `CellContent` element, not on `Pattern`. Reading it from the
  // pattern's own attribute list would find nothing in a document that writes the standard.
  Fixture f(std::string("<ofd:FillColor ") + std::string(kNs) +
            "><ofd:Pattern Width=\"10\" Height=\"10\">"
            "<ofd:CellContent Thumbnail=\"5\"/></ofd:Pattern></ofd:FillColor>");
  const ofd::schema::CT_Color color = ofd::schema::read_color(f.ctx, f.node);
  REQUIRE(color.pattern.has_value());
  REQUIRE((*color.pattern) != nullptr);
  REQUIRE((*color.pattern)->cell_content != nullptr);
  CHECK((*color.pattern)->cell_content->thumbnail == std::optional<std::string>("5"));
}

TEST(schema_page_does_not_read_a_thumbnail_on_the_pattern_element) {
  // The same attribute written where the schema does not define it is not this viewer's to use;
  // it stays unread, which the empty optional says.
  Fixture f(std::string("<ofd:FillColor ") + std::string(kNs) +
            "><ofd:Pattern Width=\"10\" Height=\"10\" Thumbnail=\"9\">"
            "<ofd:CellContent/></ofd:Pattern></ofd:FillColor>");
  const ofd::schema::CT_Color color = ofd::schema::read_color(f.ctx, f.node);
  REQUIRE(color.pattern.has_value());
  REQUIRE((*color.pattern)->cell_content != nullptr);
  CHECK(!(*color.pattern)->cell_content->thumbnail.has_value());
}
