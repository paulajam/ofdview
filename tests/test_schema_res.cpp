#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "ofd/schema/res.hpp"
#include "ofd/xml.hpp"
#include "ofd_fixture.hpp"
#include "test_framework.hpp"

namespace {

struct Fixture {
  pugi::xml_document doc;
  ofd::schema::Diagnostics diagnostics;
  ofd::schema::Ctx ctx{ofd::xml::kOfdNs, &diagnostics, "Res"};
  pugi::xml_node node;

  explicit Fixture(std::string_view xml) {
    ofd::xml::load(doc, ofd::test::as_bytes(xml), nullptr);
    node = doc.first_child();
  }
};

constexpr std::string_view kNs = "xmlns:ofd=\"http://www.ofdspec.org/2016\"";

}  // namespace

TEST(schema_res_parses_font_draw_param_color_space_and_multimedia) {
  Fixture f(std::string("<ofd:Res ") + std::string(kNs) + " BaseLoc=\"Res\">"
            "<ofd:Fonts><ofd:Font ID=\"10\" FontName=\"SimSun\" FamilyName=\"SimSun\""
            " Charset=\"prc\" Serif=\"true\" FixedWidth=\"false\" Bold=\"true\" Italic=\"false\">"
            "<ofd:FontFile>Font_10.ttf</ofd:FontFile></ofd:Font></ofd:Fonts>"
            "<ofd:DrawParams><ofd:DrawParam ID=\"2\" Relative=\"3\" LineWidth=\"0.5\""
            " Cap=\"Round\" Join=\"Bevel\" MiterLimit=\"6\" DashOffset=\"1\" DashPattern=\"2 3\">"
            "<ofd:FillColor Value=\"255 0 0\"/><ofd:StrokeColor Value=\"0 0 255\"/>"
            "</ofd:DrawParam></ofd:DrawParams>"
            "<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\" BitsPerComponent=\"8\">"
            "<ofd:Palette><ofd:CV>0 0 0</ofd:CV><ofd:CV>255 0 0</ofd:CV></ofd:Palette>"
            "</ofd:ColorSpace></ofd:ColorSpaces>"
            "<ofd:MultiMedias><ofd:MultiMedia ID=\"7\" Type=\"Image\" Format=\"PNG\">"
            "<ofd:MediaFile>Image_7.png</ofd:MediaFile></ofd:MultiMedia></ofd:MultiMedias>"
            "</ofd:Res>");
  const ofd::schema::Res res = ofd::schema::parse_res(f.ctx, f.node);
  CHECK_EQ(res.base_loc, std::string("Res"));
  REQUIRE(res.fonts.size() == 1u);
  CHECK_EQ(res.fonts[0].id, std::string("10"));
  CHECK_EQ(res.fonts[0].font_name, std::string("SimSun"));
  CHECK_EQ(res.fonts[0].charset, std::string("prc"));
  CHECK(res.fonts[0].serif);
  CHECK(res.fonts[0].bold);
  REQUIRE(res.fonts[0].font_file.has_value());
  CHECK_EQ(*res.fonts[0].font_file, std::string("Font_10.ttf"));

  REQUIRE(res.draw_params.size() == 1u);
  const ofd::schema::CT_DrawParam& param = res.draw_params[0];
  CHECK_EQ(param.id, std::string("2"));
  REQUIRE(param.relative.has_value());
  CHECK_EQ(*param.relative, std::string("3"));
  CHECK_EQ(param.line_width.value_or(0.0f), 0.5f);
  CHECK(param.cap == ofd::CapStyle::Round);
  CHECK(param.join == ofd::JoinStyle::Bevel);
  CHECK_EQ(param.miter_limit.value_or(0.0f), 6.0f);
  CHECK_EQ(param.dash_offset.value_or(-1.0f), 1.0f);
  REQUIRE(param.dash_pattern.has_value());
  CHECK_EQ(param.dash_pattern->size(), 2u);
  REQUIRE(param.fill_color.has_value());

  REQUIRE(res.color_spaces.size() == 1u);
  CHECK_EQ(res.color_spaces[0].type, std::string("RGB"));
  CHECK_EQ(res.color_spaces[0].bits_per_component, 8);
  REQUIRE(res.color_spaces[0].palette.size() == 2u);
  REQUIRE(res.color_spaces[0].palette[1].value.has_value());
  CHECK_EQ((*res.color_spaces[0].palette[1].value)[0], 255.0f);

  REQUIRE(res.multimedias.size() == 1u);
  CHECK_EQ(res.multimedias[0].type, std::string("Image"));
  REQUIRE(res.multimedias[0].format.has_value());
  CHECK_EQ(*res.multimedias[0].format, std::string("PNG"));
  CHECK_EQ(res.multimedias[0].media_file, std::string("Image_7.png"));
  CHECK(f.diagnostics.empty());
}

TEST(schema_res_parses_a_composite_graphic_unit) {
  Fixture f(std::string("<ofd:Res ") + std::string(kNs) + " BaseLoc=\"Res\">"
            "<ofd:CompositeGraphicUnits><ofd:CompositeGraphicUnit ID=\"9\" Width=\"10\""
            " Height=\"4\"><ofd:Content>"
            "<ofd:TextObject ID=\"1\" Font=\"1\" Size=\"3\" Boundary=\"0 0 10 4\">"
            "<ofd:TextCode X=\"0\" Y=\"2\">A</ofd:TextCode></ofd:TextObject>"
            "</ofd:Content></ofd:CompositeGraphicUnit></ofd:CompositeGraphicUnits></ofd:Res>");
  const ofd::schema::Res res = ofd::schema::parse_res(f.ctx, f.node);
  REQUIRE(res.composite_graphic_units.size() == 1u);
  const ofd::schema::CT_VectorG& unit = res.composite_graphic_units[0];
  CHECK_EQ(unit.id, std::string("9"));
  CHECK_EQ(unit.width, 10.0f);
  CHECK_EQ(unit.height, 4.0f);
  REQUIRE(unit.content.objects.size() == 1u);
  CHECK(std::holds_alternative<ofd::schema::TextObject>(unit.content.objects[0]));
}

TEST(schema_res_skips_an_entry_without_an_id_with_a_warning) {
  Fixture f(std::string("<ofd:Res ") + std::string(kNs) + " BaseLoc=\"Res\">"
            "<ofd:Fonts><ofd:Font FontName=\"A\"/></ofd:Fonts></ofd:Res>");
  const ofd::schema::Res res = ofd::schema::parse_res(f.ctx, f.node);
  CHECK(res.fonts.empty());
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
}

TEST(schema_res_reports_a_missing_base_loc) {
  Fixture f(std::string("<ofd:Res ") + std::string(kNs) + "/>");
  const ofd::schema::Res res = ofd::schema::parse_res(f.ctx, f.node);
  CHECK(res.base_loc.empty());
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Error), 1u);
}

TEST(schema_res_rejects_wrong_root) {
  Fixture f(std::string("<ofd:Page ") + std::string(kNs) + "/>");
  CHECK(ofd::test::throws<ofd::schema::SchemaError>(
      [&] { (void)ofd::schema::parse_res(f.ctx, f.node); }));
}

TEST(schema_res_reads_cap_and_join_in_any_case) {
  Fixture f(std::string("<ofd:Res ") + std::string(kNs) + " BaseLoc=\"Res\">"
            "<ofd:DrawParams><ofd:DrawParam ID=\"1\" Cap=\"round\" Join=\"bevel\"/>"
            "</ofd:DrawParams></ofd:Res>");
  const ofd::schema::Res res = ofd::schema::parse_res(f.ctx, f.node);
  REQUIRE(res.draw_params.size() == 1u);
  CHECK(res.draw_params[0].cap.value_or(ofd::CapStyle::Butt) == ofd::CapStyle::Round);
  CHECK(res.draw_params[0].join.value_or(ofd::JoinStyle::Miter) == ofd::JoinStyle::Bevel);
}

TEST(schema_res_keeps_a_placeholder_for_an_unreadable_palette_entry) {
  // The palette's indices are positions: dropping an entry the document wrote would make every
  // Index after it select the wrong colour.
  Fixture f(std::string("<ofd:Res ") + std::string(kNs) + " BaseLoc=\"Res\">"
            "<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\"><ofd:Palette>"
            "<ofd:CV>not a colour</ofd:CV><ofd:CV>255 0 0</ofd:CV>"
            "</ofd:Palette></ofd:ColorSpace></ofd:ColorSpaces></ofd:Res>");
  const ofd::schema::Res res = ofd::schema::parse_res(f.ctx, f.node);
  REQUIRE(res.color_spaces.size() == 1u);
  REQUIRE(res.color_spaces[0].palette.size() == 2u);
  CHECK(res.color_spaces[0].palette[0].unreadable);
  CHECK(!res.color_spaces[0].palette[0].value.has_value());
  REQUIRE(res.color_spaces[0].palette[1].value.has_value());
  CHECK_EQ((*res.color_spaces[0].palette[1].value)[0], 255.0f);
}

TEST(schema_res_reads_a_hex_palette_entry) {
  Fixture f(std::string("<ofd:Res ") + std::string(kNs) + " BaseLoc=\"Res\">"
            "<ofd:ColorSpaces><ofd:ColorSpace ID=\"5\" Type=\"RGB\"><ofd:Palette>"
            "<ofd:CV>#ee #20 #25</ofd:CV><ofd:CV>#FFF</ofd:CV>"
            "</ofd:Palette></ofd:ColorSpace></ofd:ColorSpaces></ofd:Res>");
  const ofd::schema::Res res = ofd::schema::parse_res(f.ctx, f.node);
  REQUIRE(res.color_spaces.size() == 1u);
  REQUIRE(res.color_spaces[0].palette.size() == 2u);
  REQUIRE(res.color_spaces[0].palette[0].value.has_value());
  CHECK_EQ((*res.color_spaces[0].palette[0].value)[0], 238.0f);
  CHECK(res.color_spaces[0].palette[0].hexed);
  REQUIRE(res.color_spaces[0].palette[1].value.has_value());
  CHECK_EQ(res.color_spaces[0].palette[1].value->size(), 3u);
}
