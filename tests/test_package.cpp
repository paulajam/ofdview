#include "ofd_fixture.hpp"

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/package.hpp"
#include "ofd/xml.hpp"
#include "test_framework.hpp"

using ofd::test::as_string;
using ofd::test::make_minimal_ofd;
using ofd::test::throws;

namespace {

std::string declaration() { return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"; }

const std::string kOfdNs = std::string(ofd::xml::kOfdNs);

// OFD.xml naming the document that `make_minimal_ofd` writes.
std::string ofd_xml(std::string_view doc_root) {
  return declaration() + "<ofd:OFD xmlns:ofd=\"" + kOfdNs + "\">" +
         "<ofd:DocBody><ofd:DocRoot>" + std::string(doc_root) + "</ofd:DocRoot></ofd:DocBody>" +
         "</ofd:OFD>";
}

// Document.xml with the given content of ofd:Pages and no CommonData.
std::string document_xml(std::string_view pages) {
  return declaration() + "<ofd:Document xmlns:ofd=\"" + kOfdNs + "\"><ofd:Pages>" +
         std::string(pages) + "</ofd:Pages></ofd:Document>";
}

std::vector<std::byte> make_zip(
    std::initializer_list<std::pair<std::string, std::string>> entries) {
  ofd::test::ZipWriter writer;
  for (const std::pair<std::string, std::string>& entry : entries) {
    writer.add(entry.first, entry.second);
  }
  return writer.finish();
}

}  // namespace

TEST(package_open_minimal_three_pages) {
  ofd::Package package = ofd::Package::open_bytes(make_minimal_ofd(3, 210.0f, 297.0f));

  REQUIRE(package.pages().size() == std::size_t{3});
  CHECK_EQ(package.pages()[0].id, std::string("1"));
  CHECK_EQ(package.pages()[1].id, std::string("2"));
  CHECK_EQ(package.pages()[2].id, std::string("3"));

  // BaseLoc is relative to the DocRoot directory and is exposed as a full entry name.
  CHECK_EQ(package.pages()[1].base_loc, std::string("Doc_0/Pages/Page_1/Content.xml"));

  // The parsed Document.xml is handed out as its `ofd:Document` element.
  CHECK_EQ(std::string(ofd::xml::local_name(package.document())), std::string("Document"));
}

TEST(package_reads_page_area_size) {
  const ofd::Package package = ofd::Package::open_bytes(make_minimal_ofd(1, 210.0f, 297.0f));

  REQUIRE(package.pages().size() == std::size_t{1});
  CHECK_EQ(package.pages()[0].width_mm, 210.0f);
  CHECK_EQ(package.pages()[0].height_mm, 297.0f);

  // The PhysicalBox is "x0 y0 x1 y1": a non-zero origin must not leak into the size.
  const ofd::Package offset = ofd::Package::open_bytes(
      make_zip({{"OFD.xml", ofd_xml("Doc_0/Document.xml")},
                {"Doc_0/Document.xml",
                 declaration() + "<ofd:Document xmlns:ofd=\"" + kOfdNs +
                     "\"><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>10 20 110 70"
                     "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>"
                     "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                     "</ofd:Pages></ofd:Document>"},
                {"Doc_0/Pages/Page_0/Content.xml",
                 declaration() + "<ofd:Page xmlns:ofd=\"" + kOfdNs + "\"/>"}}));
  REQUIRE(offset.pages().size() == std::size_t{1});
  CHECK_EQ(offset.pages()[0].width_mm, 100.0f);
  CHECK_EQ(offset.pages()[0].height_mm, 50.0f);
}

TEST(package_reads_page_content) {
  ofd::Package package = ofd::Package::open_bytes(make_minimal_ofd(3, 210.0f, 297.0f));

  const pugi::xml_node content = package.page_content_xml(1);
  REQUIRE(content);
  CHECK_EQ(std::string(ofd::xml::local_name(content)), std::string("Page"));
  CHECK_EQ(std::string(ofd::xml::ns_uri(content)), kOfdNs);

  // The second call is served from the cache and hands back the same document.
  CHECK(package.page_content_xml(1) == content);
}

TEST(package_entry_name_is_case_insensitive_lookup) {
  const ofd::Package package = ofd::Package::open_bytes(make_minimal_ofd(1, 210.0f, 297.0f));

  const std::vector<std::byte> lower = package.read_entry("doc_0/document.xml");
  REQUIRE(!lower.empty());
  CHECK(as_string(lower).find("<ofd:Document") != std::string::npos);
  CHECK_EQ(as_string(package.read_entry("Doc_0/Document.xml")), as_string(lower));
}

TEST(package_rejects_missing_ofd_xml) {
  const std::vector<std::byte> zip =
      make_zip({{"Doc_0/Document.xml", document_xml("<ofd:Page ID=\"1\" BaseLoc=\"c.xml\"/>")}});

  CHECK(throws<ofd::PackageError>([&] { (void)ofd::Package::open_bytes(zip); }));
}

TEST(package_rejects_missing_document) {
  // OFD.xml names a DocRoot the archive does not contain.
  const std::vector<std::byte> zip = make_zip({{"OFD.xml", ofd_xml("Doc_0/Document.xml")}});

  CHECK(throws<ofd::PackageError>([&] { (void)ofd::Package::open_bytes(zip); }));
}

TEST(package_rejects_page_without_baseloc) {
  const std::vector<std::byte> zip = make_zip(
      {{"OFD.xml", ofd_xml("Doc_0/Document.xml")},
       {"Doc_0/Document.xml", document_xml("<ofd:Page ID=\"1\"/>")}});

  CHECK(throws<ofd::PackageError>([&] { (void)ofd::Package::open_bytes(zip); }));
}

TEST(package_public_res_xml_resolves_against_document) {
  // Without a PublicRes the node is empty rather than absent-by-crash.
  const ofd::Package minimal = ofd::Package::open_bytes(make_minimal_ofd(1, 210.0f, 297.0f));
  CHECK(minimal.public_res_xml().empty());

  // A declared PublicRes is a file name relative to BaseLoc, which is itself relative
  // to the document directory.
  const ofd::Package declared = ofd::Package::open_bytes(make_zip(
      {{"OFD.xml", ofd_xml("Doc_0/Document.xml")},
       {"Doc_0/Document.xml",
        declaration() + "<ofd:Document xmlns:ofd=\"" + kOfdNs +
            "\"><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 297"
            "</ofd:PhysicalBox></ofd:PageArea>"
            "<ofd:PublicRes BaseLoc=\"Res\">PublicRes.xml</ofd:PublicRes></ofd:CommonData>"
            "<ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
            "</ofd:Pages></ofd:Document>"},
       {"Doc_0/Res/PublicRes.xml",
        declaration() + "<ofd:Res xmlns:ofd=\"" + kOfdNs + "\"><ofd:Fonts/></ofd:Res>"},
       {"Doc_0/Pages/Page_0/Content.xml",
        declaration() + "<ofd:Page xmlns:ofd=\"" + kOfdNs + "\"/>"}}));

  const pugi::xml_node res = declared.public_res_xml();
  REQUIRE(res);
  CHECK_EQ(std::string(ofd::xml::local_name(res)), std::string("Res"));
}
