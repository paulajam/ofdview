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

TEST(schema_page_rejects_wrong_root) {
  Fixture f(std::string("<ofd:Res ") + std::string(kNs) + "/>");
  CHECK(ofd::test::throws<ofd::schema::SchemaError>(
      [&] { (void)ofd::schema::parse_page(f.ctx, f.node); }));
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
