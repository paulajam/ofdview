#include <optional>
#include <string>
#include <string_view>

#include "ofd/schema/document.hpp"
#include "ofd/schema/ofd.hpp"
#include "ofd/xml.hpp"
#include "ofd_fixture.hpp"
#include "test_framework.hpp"

namespace {

struct Fixture {
  pugi::xml_document doc;
  ofd::schema::Diagnostics diagnostics;
  ofd::schema::Ctx ctx{ofd::xml::kOfdNs, &diagnostics, "Document"};
  pugi::xml_node node;

  explicit Fixture(std::string_view xml, std::string_view path = "Document") {
    ctx.path = std::string(path);
    ofd::xml::load(doc, ofd::test::as_bytes(xml), nullptr);
    node = doc.first_child();
  }
};

constexpr std::string_view kNs = "xmlns:ofd=\"http://www.ofdspec.org/2016\"";

}  // namespace

TEST(schema_document_parses_page_area_as_x_y_w_h) {
  Fixture f(std::string("<ofd:Document ") + std::string(kNs) + "><ofd:CommonData>"
            "<ofd:MaxUnitID>100</ofd:MaxUnitID>"
            "<ofd:PageArea><ofd:PhysicalBox>10 10 210 297</ofd:PhysicalBox></ofd:PageArea>"
            "</ofd:CommonData><ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
            "</ofd:Pages></ofd:Document>");
  const ofd::schema::Document document = ofd::schema::parse_document(f.ctx, f.node);
  CHECK_EQ(document.common_data.max_unit_id, 100u);
  CHECK(document.common_data.has_page_area);
  CHECK_EQ(document.common_data.page_area.physical_box.x, 10.0f);
  CHECK_EQ(document.common_data.page_area.physical_box.y, 10.0f);
  // 表 2: the last two values are the width and the height, not the far corner.
  CHECK_EQ(document.common_data.page_area.physical_box.w, 210.0f);
  CHECK_EQ(document.common_data.page_area.physical_box.h, 297.0f);
  REQUIRE(document.pages.size() == 1u);
  CHECK_EQ(document.pages[0].id, std::string("1"));
  CHECK_EQ(document.pages[0].base_loc, std::string("Pages/Page_0/Content.xml"));
  CHECK(f.diagnostics.empty());
}

TEST(schema_document_parses_pages_templates_and_resources_in_order) {
  Fixture f(std::string("<ofd:Document ") + std::string(kNs) + "><ofd:CommonData>"
            "<ofd:MaxUnitID>9</ofd:MaxUnitID>"
            "<ofd:PageArea><ofd:PhysicalBox>0 0 210 140</ofd:PhysicalBox></ofd:PageArea>"
            "<ofd:PublicRes>Res/PublicRes.xml</ofd:PublicRes>"
            "<ofd:PublicRes>Res/PublicRes2.xml</ofd:PublicRes>"
            "<ofd:DocumentRes>Res/DocumentRes.xml</ofd:DocumentRes>"
            "<ofd:TemplatePage ID=\"2\" BaseLoc=\"TPLS/Tpl_0/Content.xml\" ZOrder=\"Foreground\"/>"
            "<ofd:DefaultCS>5</ofd:DefaultCS>"
            "</ofd:CommonData><ofd:Pages>"
            "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
            "<ofd:Page ID=\"2\" BaseLoc=\"Pages/Page_1/Content.xml\"/></ofd:Pages></ofd:Document>");
  const ofd::schema::Document document = ofd::schema::parse_document(f.ctx, f.node);
  CHECK_EQ(document.common_data.public_res.size(), 2u);
  CHECK_EQ(document.common_data.public_res[1].loc, std::string("Res/PublicRes2.xml"));
  CHECK_EQ(document.common_data.document_res.size(), 1u);
  REQUIRE(document.common_data.template_pages.size() == 1u);
  CHECK_EQ(document.common_data.template_pages[0].id, std::string("2"));
  CHECK(document.common_data.template_pages[0].z_order == ofd::schema::TemplateOrder::Foreground);
  REQUIRE(document.common_data.default_cs.has_value());
  CHECK_EQ(*document.common_data.default_cs, std::string("5"));
  REQUIRE(document.pages.size() == 2u);
  CHECK_EQ(document.pages[1].id, std::string("2"));
}

TEST(schema_document_reads_permissions_and_view_preferences) {
  Fixture f(std::string("<ofd:Document ") + std::string(kNs) + "><ofd:CommonData>"
            "<ofd:MaxUnitID>1</ofd:MaxUnitID>"
            "<ofd:PageArea><ofd:PhysicalBox>0 0 1 1</ofd:PhysicalBox></ofd:PageArea>"
            "</ofd:CommonData><ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"p\"/></ofd:Pages>"
            "<ofd:Permissions><ofd:Edit>false</ofd:Edit>"
            "<ofd:Print Printable=\"true\" Copies=\"2\"/></ofd:Permissions>"
            "<ofd:VPreferences><ofd:PageMode>UseOutlines</ofd:PageMode>"
            "<ofd:ZoomMode>FitWidth</ofd:ZoomMode></ofd:VPreferences></ofd:Document>");
  const ofd::schema::Document document = ofd::schema::parse_document(f.ctx, f.node);
  REQUIRE(document.permissions.has_value());
  CHECK_EQ(document.permissions->edit.value_or(true), false);
  CHECK_EQ(document.permissions->print_printable.value_or(false), true);
  CHECK_EQ(document.permissions->print_copies.value_or(0), 2);
  REQUIRE(document.view_preferences.has_value());
  REQUIRE(document.view_preferences->page_mode.has_value());
  CHECK_EQ(*document.view_preferences->page_mode, std::string("UseOutlines"));
  REQUIRE(document.view_preferences->zoom_mode.has_value());
  CHECK_EQ(*document.view_preferences->zoom_mode, std::string("FitWidth"));
}

TEST(schema_document_reports_a_missing_physical_box) {
  Fixture f(std::string("<ofd:Document ") + std::string(kNs) + "><ofd:CommonData>"
            "<ofd:MaxUnitID>1</ofd:MaxUnitID><ofd:PageArea/></ofd:CommonData>"
            "<ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"p\"/></ofd:Pages></ofd:Document>");
  const ofd::schema::Document document = ofd::schema::parse_document(f.ctx, f.node);
  CHECK_EQ(document.common_data.page_area.physical_box.w, 0.0f);
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Error), 1u);
}

TEST(schema_ofd_parses_docbody_docroot_and_signatures) {
  Fixture f(std::string("<ofd:OFD ") + std::string(kNs) + " Version=\"1.0\" DocType=\"OFD\">"
            "<ofd:DocBody><ofd:DocInfo><ofd:DocID>abc</ofd:DocID>"
            "<ofd:Title>Invoice</ofd:Title><ofd:CreationDate>2024-01-02</ofd:CreationDate>"
            "</ofd:DocInfo><ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot>"
            "<ofd:Versions><ofd:Version ID=\"1\" Index=\"0\" Current=\"true\""
            " BaseLoc=\"Doc_0/Versions/Version_0.xml\"/></ofd:Versions>"
            "<ofd:Signatures>/Doc_0/Signs/Signatures.xml</ofd:Signatures>"
            "</ofd:DocBody></ofd:OFD>",
            "OFD");
  const ofd::schema::OFD ofd = ofd::schema::parse_ofd(f.ctx, f.node);
  REQUIRE(ofd.version.has_value());
  CHECK_EQ(*ofd.version, std::string("1.0"));
  REQUIRE(ofd.bodies.size() == 1u);
  const ofd::schema::DocBody& body = ofd.bodies[0];
  CHECK_EQ(body.doc_info.doc_id, std::string("abc"));
  REQUIRE(body.doc_info.title.has_value());
  CHECK_EQ(*body.doc_info.title, std::string("Invoice"));
  CHECK_EQ(body.doc_root, std::string("Doc_0/Document.xml"));
  REQUIRE(body.signatures.has_value());
  CHECK_EQ(*body.signatures, std::string("/Doc_0/Signs/Signatures.xml"));
  REQUIRE(body.versions.size() == 1u);
  CHECK_EQ(body.versions[0].index, 0);
  CHECK(body.versions[0].current);
  CHECK_EQ(body.versions[0].base_loc, std::string("Doc_0/Versions/Version_0.xml"));
}

TEST(schema_document_rejects_wrong_root) {
  Fixture f(std::string("<ofd:Page ") + std::string(kNs) + "/>");
  CHECK(ofd::test::throws<ofd::schema::SchemaError>(
      [&] { (void)ofd::schema::parse_document(f.ctx, f.node); }));
}

TEST(schema_document_reports_an_absent_page_id) {
  // Document.xsd marks `Page@ID` required, and `BaseLoc` two lines over is already read that way.
  // A page the viewer could not identify is reported instead of being skipped silently.
  Fixture f(std::string("<ofd:Document ") + std::string(kNs) + "><ofd:CommonData>"
            "<ofd:MaxUnitID>1</ofd:MaxUnitID>"
            "<ofd:PageArea><ofd:PhysicalBox>0 0 1 1</ofd:PhysicalBox></ofd:PageArea>"
            "</ofd:CommonData><ofd:Pages><ofd:Page BaseLoc=\"Pages/Page_0/Content.xml\"/>"
            "</ofd:Pages></ofd:Document>");
  (void)ofd::schema::parse_document(f.ctx, f.node);
  REQUIRE(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Error) == 1u);
  CHECK(f.diagnostics.entries().front().path.find("@ID") != std::string::npos);
}

TEST(schema_document_reports_a_template_page_body_slot) {
  // A page's `Template@ZOrder="Body"` is a compatibility spelling and is reported as Legacy.
  // A template page's own default slot is read the same way, by the same rule.
  Fixture f(std::string("<ofd:Document ") + std::string(kNs) + "><ofd:CommonData>"
            "<ofd:MaxUnitID>1</ofd:MaxUnitID>"
            "<ofd:PageArea><ofd:PhysicalBox>0 0 1 1</ofd:PhysicalBox></ofd:PageArea>"
            "<ofd:TemplatePage ID=\"2\" BaseLoc=\"TPLS/Tpl_0/Content.xml\" ZOrder=\"Body\"/>"
            "</ofd:CommonData><ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"p\"/></ofd:Pages>"
            "</ofd:Document>");
  const ofd::schema::Document document = ofd::schema::parse_document(f.ctx, f.node);
  REQUIRE(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy) == 1u);
  REQUIRE(document.common_data.template_pages.size() == 1u);
  CHECK(document.common_data.template_pages[0].z_order == ofd::schema::TemplateOrder::Body);
}

TEST(schema_document_reports_an_unknown_template_page_slot) {
  // A slot the schema does not name is read as Background -- the schema's default -- and reported,
  // exactly as the page's own `Template@ZOrder` is.
  Fixture f(std::string("<ofd:Document ") + std::string(kNs) + "><ofd:CommonData>"
            "<ofd:MaxUnitID>1</ofd:MaxUnitID>"
            "<ofd:PageArea><ofd:PhysicalBox>0 0 1 1</ofd:PhysicalBox></ofd:PageArea>"
            "<ofd:TemplatePage ID=\"2\" BaseLoc=\"TPLS/Tpl_0/Content.xml\" ZOrder=\"Sideways\"/>"
            "</ofd:CommonData><ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"p\"/></ofd:Pages>"
            "</ofd:Document>");
  const ofd::schema::Document document = ofd::schema::parse_document(f.ctx, f.node);
  REQUIRE(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Legacy) == 1u);
  REQUIRE(document.common_data.template_pages.size() == 1u);
  CHECK(document.common_data.template_pages[0].z_order == ofd::schema::TemplateOrder::Background);
}
