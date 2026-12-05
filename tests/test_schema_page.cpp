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
  CHECK_EQ(axial.extend, 1);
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
