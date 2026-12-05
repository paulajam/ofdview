#include <optional>
#include <string>
#include <string_view>

#include "ofd/schema/extended.hpp"
#include "ofd/xml.hpp"
#include "ofd_fixture.hpp"
#include "test_framework.hpp"

namespace {

struct Fixture {
  pugi::xml_document doc;
  ofd::schema::Diagnostics diagnostics;
  ofd::schema::Ctx ctx{ofd::xml::kOfdNs, &diagnostics, "Root"};
  pugi::xml_node node;

  explicit Fixture(std::string_view xml) {
    ofd::xml::load(doc, ofd::test::as_bytes(xml), nullptr);
    node = doc.first_child();
  }
};

constexpr std::string_view kNs = "xmlns:ofd=\"http://www.ofdspec.org/2016\"";

}  // namespace

TEST(schema_annotations_parses_pages) {
  Fixture f(std::string("<ofd:Annotations ") + std::string(kNs) + ">"
            "<ofd:Page PageID=\"1\"><ofd:FileLoc>Annots/Page_0/Annot.xml</ofd:FileLoc></ofd:Page>"
            "<ofd:Page PageID=\"2\"><ofd:FileLoc>Annots/Page_1/Annot.xml</ofd:FileLoc></ofd:Page>"
            "</ofd:Annotations>");
  const ofd::schema::AnnotationsFile file = ofd::schema::parse_annotations_file(f.ctx, f.node);
  REQUIRE(file.pages.size() == 2u);
  CHECK_EQ(file.pages[0].page_id, std::string("1"));
  CHECK_EQ(file.pages[1].file_loc, std::string("Annots/Page_1/Annot.xml"));
}

TEST(schema_annotation_parses_an_appearance) {
  Fixture f(std::string("<ofd:PageAnnot ") + std::string(kNs) + ">"
            "<ofd:Annot ID=\"1\" Type=\"Stamp\" Creator=\"iOFD\" LastModDate=\"2024-01-02\""
            " Visible=\"true\" Subtype=\"Seal\" Print=\"false\" NoZoom=\"true\""
            " NoRotate=\"false\" ReadOnly=\"true\">"
            "<ofd:Remark>a remark</ofd:Remark>"
            "<ofd:Parameters><ofd:Parameter Name=\"x\">1</ofd:Parameter></ofd:Parameters>"
            "<ofd:Appearance Boundary=\"1 2 3 4\">"
            "<ofd:PathObject ID=\"2\" Data=\"M 0 0 L 1 1\"/></ofd:Appearance>"
            "</ofd:Annot></ofd:PageAnnot>");
  const ofd::schema::Annotations annots = ofd::schema::parse_annotations(f.ctx, f.node);
  REQUIRE(annots.annots.size() == 1u);
  const ofd::schema::PageAnnot& annot = annots.annots[0];
  REQUIRE(annot.id.has_value());
  CHECK_EQ(*annot.id, std::string("1"));
  CHECK_EQ(annot.type, std::string("Stamp"));
  CHECK_EQ(annot.creator, std::string("iOFD"));
  CHECK_EQ(annot.last_mod_date, std::string("2024-01-02"));
  REQUIRE(annot.subtype.has_value());
  CHECK_EQ(*annot.subtype, std::string("Seal"));
  CHECK_EQ(annot.print, false);
  CHECK_EQ(annot.no_zoom, true);
  REQUIRE(annot.remark.has_value());
  CHECK_EQ(*annot.remark, std::string("a remark"));
  REQUIRE(annot.parameters.size() == 1u);
  CHECK_EQ(annot.parameters[0].first, std::string("x"));
  CHECK_EQ(annot.parameters[0].second, std::string("1"));
  REQUIRE(annot.appearance_boundary.has_value());
  CHECK_EQ(annot.appearance_boundary->w, 3.0f);
  CHECK_EQ(annot.appearance.objects.size(), 1u);
}

TEST(schema_attachments_parses_entries) {
  Fixture f(std::string("<ofd:Attachments ") + std::string(kNs) + ">"
            "<ofd:Attachment ID=\"1\" Name=\"invoice.xml\" Format=\"XML\" Size=\"12.5\""
            " Visible=\"false\" Usage=\"none\">"
            "<ofd:FileLoc>Attachs/invoice.xml</ofd:FileLoc></ofd:Attachment></ofd:Attachments>");
  const ofd::schema::Attachments attachments = ofd::schema::parse_attachments(f.ctx, f.node);
  REQUIRE(attachments.attachments.size() == 1u);
  CHECK_EQ(attachments.attachments[0].id, std::string("1"));
  CHECK_EQ(attachments.attachments[0].name, std::string("invoice.xml"));
  REQUIRE(attachments.attachments[0].format.has_value());
  CHECK_EQ(*attachments.attachments[0].format, std::string("XML"));
  CHECK_EQ(attachments.attachments[0].size.value_or(0.0f), 12.5f);
  CHECK_EQ(attachments.attachments[0].visible, false);
  CHECK_EQ(attachments.attachments[0].file_loc, std::string("Attachs/invoice.xml"));
}

TEST(schema_attachments_reports_a_missing_name) {
  Fixture f(std::string("<ofd:Attachments ") + std::string(kNs) + ">"
            "<ofd:Attachment ID=\"1\"><ofd:FileLoc>f</ofd:FileLoc></ofd:Attachment>"
            "</ofd:Attachments>");
  (void)ofd::schema::parse_attachments(f.ctx, f.node);
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Error), 1u);
}

TEST(schema_custom_tags_parses_entries) {
  Fixture f(std::string("<ofd:CustomTags ") + std::string(kNs) + ">"
            "<ofd:CustomTag NameSpace=\"http://example.com/tags\">"
            "<ofd:SchemaLoc>Tags/schema.xsd</ofd:SchemaLoc>"
            "<ofd:FileLoc>Tags/tags.xml</ofd:FileLoc></ofd:CustomTag></ofd:CustomTags>");
  const ofd::schema::CustomTags tags = ofd::schema::parse_custom_tags(f.ctx, f.node);
  REQUIRE(tags.tags.size() == 1u);
  CHECK_EQ(tags.tags[0].namespace_uri, std::string("http://example.com/tags"));
  REQUIRE(tags.tags[0].schema_loc.has_value());
  CHECK_EQ(*tags.tags[0].schema_loc, std::string("Tags/schema.xsd"));
  CHECK_EQ(tags.tags[0].file_loc, std::string("Tags/tags.xml"));
}

TEST(schema_extensions_parses_properties_and_data) {
  Fixture f(std::string("<ofd:Extensions ") + std::string(kNs) + ">"
            "<ofd:Extension AppName=\"App\" Company=\"Co\" AppVersion=\"1\""
            " Date=\"2024-01-02\" RefId=\"7\">"
            "<ofd:Property Name=\"k\" Type=\"string\">v</ofd:Property>"
            "<ofd:Data>raw</ofd:Data></ofd:Extension></ofd:Extensions>");
  const ofd::schema::Extensions extensions = ofd::schema::parse_extensions(f.ctx, f.node);
  REQUIRE(extensions.extensions.size() == 1u);
  const ofd::schema::CT_Extension& extension = extensions.extensions[0];
  CHECK_EQ(extension.app_name, std::string("App"));
  CHECK_EQ(extension.ref_id, std::string("7"));
  REQUIRE(extension.properties.size() == 1u);
  CHECK_EQ(extension.properties[0].first, std::string("k"));
  CHECK_EQ(extension.properties[0].second, std::string("v"));
  REQUIRE(extension.data.has_value());
  CHECK_EQ(*extension.data, std::string("raw"));
}

TEST(schema_version_parses_files) {
  Fixture f(std::string("<ofd:DocVersion ") + std::string(kNs) + " ID=\"1\" Version=\"1\""
            " Name=\"v1\" CreationDate=\"2024-01-02\"><ofd:FileList>"
            "<ofd:File ID=\"1\">Doc_0/Document.xml</ofd:File>"
            "<ofd:File ID=\"2\">Doc_0/Pages/Page_0/Content.xml</ofd:File></ofd:FileList>"
            "<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocVersion>");
  const ofd::schema::DocVersion version = ofd::schema::parse_version(f.ctx, f.node);
  CHECK_EQ(version.id, std::string("1"));
  REQUIRE(version.name.has_value());
  CHECK_EQ(*version.name, std::string("v1"));
  REQUIRE(version.files.size() == 2u);
  CHECK_EQ(version.files[1].loc, std::string("Doc_0/Pages/Page_0/Content.xml"));
  CHECK_EQ(version.doc_root, std::string("Doc_0/Document.xml"));
}
