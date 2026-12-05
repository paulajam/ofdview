#include "ofd_fixture.hpp"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <system_error>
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

// Document.xml with one 210 x 297 page whose CommonData declares
// Res/PublicRes.xml as its PublicRes.
std::string document_xml_with_public_res() {
  return declaration() + "<ofd:Document xmlns:ofd=\"" + kOfdNs +
         "\"><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 297"
         "</ofd:PhysicalBox></ofd:PageArea>"
         "<ofd:PublicRes BaseLoc=\"Res\">PublicRes.xml</ofd:PublicRes></ofd:CommonData>"
         "<ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
         "</ofd:Pages></ofd:Document>";
}

// A page content document, the minimum the package layer accepts.
std::string page_xml() {
  return declaration() + "<ofd:Page xmlns:ofd=\"" + kOfdNs + "\"/>";
}

// Removes `path` when the test leaves scope, including through a REQUIRE abort or an
// exception, so a failing case never leaves a file behind.
class TempFileGuard {
 public:
  explicit TempFileGuard(std::filesystem::path path) : path_(std::move(path)) {}
  ~TempFileGuard() {
    std::error_code ignored;
    std::filesystem::remove(path_, ignored);
  }
  TempFileGuard(const TempFileGuard&) = delete;
  TempFileGuard& operator=(const TempFileGuard&) = delete;
  TempFileGuard(TempFileGuard&&) = delete;
  TempFileGuard& operator=(TempFileGuard&&) = delete;

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

std::vector<std::byte> make_zip(
    std::initializer_list<std::pair<std::string, std::string>> entries) {
  ofd::test::ZipWriter writer;
  for (const std::pair<std::string, std::string>& entry : entries) {
    writer.add(entry.first, entry.second);
  }
  return writer.finish();
}

// A one-page package whose Document.xml PageArea carries `box` as written.
std::vector<std::byte> make_package_with_box(std::string_view box) {
  return make_zip({
      {"OFD.xml", ofd_xml("Doc_0/Document.xml")},
      {"Doc_0/Document.xml",
       declaration() + "<ofd:Document xmlns:ofd=\"" + kOfdNs +
           "\"><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>" + std::string(box) +
           "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>"
           "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/></ofd:Pages>"
           "</ofd:Document>"},
      {"Doc_0/Pages/Page_0/Content.xml", page_xml()},
  });
}

// A one-page package that also carries `files`, for the tests that read entries which are not
// part of the document structure.
std::vector<std::byte> make_package_with_files(
    std::initializer_list<std::pair<std::string, std::string>> files) {
  ofd::test::ZipWriter writer;
  writer.add("OFD.xml", ofd_xml("Doc_0/Document.xml"));
  writer.add("Doc_0/Document.xml", document_xml_with_public_res());
  writer.add("Doc_0/Pages/Page_0/Content.xml", page_xml());
  for (const std::pair<std::string, std::string>& file : files) {
    writer.add(file.first, file.second);
  }
  return writer.finish();
}

}  // namespace

TEST(package_opens_a_document_written_in_the_ofd_1_0_namespace) {
  // The namespace a document declares is not its format: an OFD 1.0 package (what Foxit and
  // older generators write) has to open exactly like a 2016 one.
  const ofd::Package legacy =
      ofd::Package::open_bytes(ofd::test::make_minimal_ofd_in("http://www.ofdspec.org"));
  REQUIRE(legacy.pages().size() == std::size_t{1});
  CHECK_EQ(legacy.pages()[0].id, std::string("7"));
  CHECK_EQ(legacy.pages()[0].width_mm, 210.0f);
}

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

  // ST_Box is "x y w h" (表 2): a non-zero origin must not leak into the size, and the last two
  // values are the width and the height themselves.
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
  CHECK_EQ(offset.pages()[0].width_mm, 110.0f);
  CHECK_EQ(offset.pages()[0].height_mm, 70.0f);
}

TEST(package_reads_a_fractional_physical_box) {
  // A box in millimetres is not integral, and it has to be read the same way whatever locale the
  // host set: a comma-decimal C locale reads "210.5" as 210 and stops, which would make the page
  // 210 mm wide instead of 210.5.
  const ofd::Package package = ofd::Package::open_bytes(make_package_with_box("0 0 210.5 297.5"));

  REQUIRE(package.pages().size() == std::size_t{1});
  CHECK_EQ(package.pages()[0].width_mm, 210.5f);
  CHECK_EQ(package.pages()[0].height_mm, 297.5f);
}

TEST(package_rejects_a_non_finite_physical_box) {
  // std::from_chars reads "nan" and "inf" as numbers; neither is a page size a later clamp or
  // comparison can be trusted with, so the box as a whole is rejected.
  CHECK(throws<ofd::PackageError>(
      [] { (void)ofd::Package::open_bytes(make_package_with_box("nan 0 210 297")); }));
  CHECK(throws<ofd::PackageError>(
      [] { (void)ofd::Package::open_bytes(make_package_with_box("0 0 inf 297")); }));
}

TEST(package_rejects_a_physical_box_without_area) {
  // The page size is the box's extent, so a present box that covers nothing is a document with no
  // page to show rather than a page of negative or zero size.
  CHECK(throws<ofd::PackageError>(
      [] { (void)ofd::Package::open_bytes(make_package_with_box("210 297 0 0")); }));
  CHECK(throws<ofd::PackageError>(
      [] { (void)ofd::Package::open_bytes(make_package_with_box("0 0 0 297")); }));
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

TEST(package_read_entry_cached_inflates_an_entry_once) {
  ofd::Package package =
      ofd::Package::open_bytes(make_package_with_files({{"Doc_0/Res/picture.png", "a picture"}}));
  const int before = package.extract_count();

  const std::vector<std::byte> first = package.read_entry_cached("Doc_0/Res/picture.png");
  CHECK_EQ(package.extract_count(), before + 1);
  CHECK_EQ(as_string(first), std::string("a picture"));

  // The second read is served from the cache: laying the same page out again is what would ask
  // for it, and inflating it again is what the cache is there to avoid.
  CHECK_EQ(as_string(package.read_entry_cached("Doc_0/Res/picture.png")),
           as_string(first));
  CHECK_EQ(package.extract_count(), before + 1);

  // read_entry is the primitive and stays uncached, so a caller that wants the archive read
  // again still can.
  static_cast<void>(package.read_entry("Doc_0/Res/picture.png"));
  CHECK_EQ(package.extract_count(), before + 2);
}

TEST(package_read_entry_cache_evicts_over_its_budget) {
  ofd::Package package = ofd::Package::open_bytes(make_package_with_files(
      {{"Doc_0/a.bin", "aaaa"}, {"Doc_0/b.bin", "bbbb"}, {"Doc_0/c.bin", "cccc"}}));
  // Four bytes an entry and a ten-byte budget: two fit, and the third makes room by evicting
  // whichever was used longest ago.
  package.set_entry_cache_budget(10);
  const int before = package.extract_count();

  static_cast<void>(package.read_entry_cached("Doc_0/a.bin"));
  static_cast<void>(package.read_entry_cached("Doc_0/b.bin"));
  CHECK_EQ(package.extract_count(), before + 2);

  // The third evicts a.bin, which is the one the layout asked for least recently.
  static_cast<void>(package.read_entry_cached("Doc_0/c.bin"));
  CHECK_EQ(package.extract_count(), before + 3);
  static_cast<void>(package.read_entry_cached("Doc_0/b.bin"));
  CHECK_EQ(package.extract_count(), before + 3);

  // a.bin was evicted, so asking for it again reads the archive; b.bin is still cached.
  static_cast<void>(package.read_entry_cached("Doc_0/a.bin"));
  CHECK_EQ(package.extract_count(), before + 4);
}

TEST(package_page_content_cache_is_bounded) {
  // More pages than stay parsed: walking the document and coming back to the first page reads
  // it again instead of the package holding every page's XML for as long as it is open.
  ofd::Package package = ofd::Package::open_bytes(make_minimal_ofd(10, 210.0f, 297.0f));
  for (std::size_t page = 0; page < package.pages().size(); ++page) {
    REQUIRE(package.page_content_xml(page));
  }
  const int before = package.extract_count();

  const pugi::xml_node first = package.page_content_xml(0);
  REQUIRE(first);
  CHECK_EQ(package.extract_count(), before + 1);
  CHECK_EQ(std::string(ofd::xml::local_name(first)), std::string("Page"));

  // A page still inside the cache is not read again.
  const int after_first = package.extract_count();
  CHECK(package.page_content_xml(9) == package.page_content_xml(9));
  CHECK_EQ(package.extract_count(), after_first);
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

TEST(package_open_ignores_broken_public_res) {
  // Resources are the resource layer's business: a package that declares a PublicRes but
  // ships it absent or not well formed must still open, because the page list is all
  // open_* owes. The accessor reports the failure as an empty node instead.
  const std::vector<std::byte> absent_zip =
      make_zip({{"OFD.xml", ofd_xml("Doc_0/Document.xml")},
                {"Doc_0/Document.xml", document_xml_with_public_res()},
                {"Doc_0/Pages/Page_0/Content.xml", page_xml()}});
  const ofd::Package absent = ofd::Package::open_bytes(absent_zip);
  REQUIRE(absent.pages().size() == std::size_t{1});
  CHECK_EQ(absent.pages()[0].width_mm, 210.0f);
  CHECK(absent.public_res_xml().empty());

  const std::vector<std::byte> malformed_zip =
      make_zip({{"OFD.xml", ofd_xml("Doc_0/Document.xml")},
                {"Doc_0/Document.xml", document_xml_with_public_res()},
                {"Doc_0/Res/PublicRes.xml",
                 declaration() + "<ofd:Res xmlns:ofd=\"" + kOfdNs + "\"><ofd:Fonts>"},
                {"Doc_0/Pages/Page_0/Content.xml", page_xml()}});
  const ofd::Package malformed = ofd::Package::open_bytes(malformed_zip);
  REQUIRE(malformed.pages().size() == std::size_t{1});
  CHECK(malformed.public_res_xml().empty());
  // The failed parse is remembered: asking again must neither retry nor throw.
  CHECK(malformed.public_res_xml().empty());
}

TEST(package_open_file_reads_package) {
  const TempFileGuard file(std::filesystem::temp_directory_path() /
                           "ofdview_test_package_open_file.ofd");

  const std::vector<std::byte> bytes = make_minimal_ofd(1, 210.0f, 297.0f);
  {
    std::ofstream out(file.path(), std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    REQUIRE(out.good());
  }

  const ofd::Package package = ofd::Package::open_file(file.path());
  REQUIRE(package.pages().size() == std::size_t{1});
  CHECK_EQ(package.pages()[0].width_mm, 210.0f);
}

TEST(package_open_file_rejects_missing_path) {
  const TempFileGuard file(std::filesystem::temp_directory_path() /
                           "ofdview_test_package_absent.ofd");
  // Make the precondition explicit rather than trusting a clean temp directory.
  std::error_code ignored;
  std::filesystem::remove(file.path(), ignored);

  CHECK(throws<ofd::PackageError>([&] { (void)ofd::Package::open_file(file.path()); }));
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

TEST(package_reads_template_pages) {
  // Document.xml declares a template page by ID; the archive entry's directory is spelled
  // differently from the BaseLoc, exactly as a real e-invoice writes it.
  const std::vector<std::byte> zip = make_zip({
      {"OFD.xml", ofd_xml("Doc_0/Document.xml")},
      {"Doc_0/Document.xml",
       declaration() + "<ofd:Document xmlns:ofd=\"" + kOfdNs +
           "\"><ofd:CommonData>"
           "<ofd:TemplatePage ID=\"2\" BaseLoc=\"TPLS/Tpl_0/Content.xml\"/>"
           "<ofd:PageArea><ofd:PhysicalBox>0 0 210 140</ofd:PhysicalBox></ofd:PageArea>"
           "</ofd:CommonData><ofd:Pages>"
           "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/></ofd:Pages></ofd:Document>"},
      {"Doc_0/Pages/Page_0/Content.xml", page_xml()},
      {"Doc_0/Tpls/Tpl_0/Content.xml",
       declaration() + "<ofd:Page xmlns:ofd=\"" + kOfdNs +
           "\"><ofd:Content><ofd:Layer/></ofd:Content></ofd:Page>"},
  });
  const ofd::Package package = ofd::Package::open_bytes(zip);

  CHECK_EQ(std::string(package.template_page_entry("2")),
           std::string("Doc_0/TPLS/Tpl_0/Content.xml"));
  CHECK(package.template_page_entry("missing").empty());

  const pugi::xml_node root = package.template_page_xml("2");
  REQUIRE(root);
  CHECK_EQ(std::string(ofd::xml::local_name(root)), std::string("Page"));
  CHECK(package.template_page_xml("missing").empty());
}

TEST(package_resource_reference_without_baseloc_uses_document_dir) {
  // A real e-invoice writes `<ofd:DocumentRes>DocumentRes.xml</ofd:DocumentRes>` with no
  // BaseLoc: the entry is then relative to the document directory, not the package root.
  const std::vector<std::byte> zip = make_zip({
      {"OFD.xml", ofd_xml("Doc_0/Document.xml")},
      {"Doc_0/Document.xml",
       declaration() + "<ofd:Document xmlns:ofd=\"" + kOfdNs +
           "\"><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 140"
           "</ofd:PhysicalBox></ofd:PageArea>"
           "<ofd:PublicRes>PublicRes.xml</ofd:PublicRes>"
           "<ofd:DocumentRes>DocumentRes.xml</ofd:DocumentRes></ofd:CommonData>"
           "<ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/></ofd:Pages>"
           "</ofd:Document>"},
      {"Doc_0/Pages/Page_0/Content.xml", page_xml()},
      {"Doc_0/PublicRes.xml",
       declaration() + "<ofd:Res xmlns:ofd=\"" + kOfdNs +
           "\"><ofd:Fonts><ofd:Font ID=\"9\" FontName=\"f\" FamilyName=\"f\"/></ofd:Fonts>"
           "</ofd:Res>"},
      {"Doc_0/DocumentRes.xml",
       declaration() + "<ofd:Res xmlns:ofd=\"" + kOfdNs + "\"/>"},
  });
  const ofd::Package package = ofd::Package::open_bytes(zip);

  CHECK_EQ(std::string(package.public_res_entry()), std::string("Doc_0/PublicRes.xml"));
  CHECK_EQ(std::string(package.document_res_entry()), std::string("Doc_0/DocumentRes.xml"));
  REQUIRE(package.public_res_xml());
  CHECK_EQ(std::string(ofd::xml::local_name(package.public_res_xml())), std::string("Res"));
}

TEST(package_keeps_every_public_res_and_document_res_in_order) {
  const std::vector<std::byte> zip = make_zip({
      {"OFD.xml", ofd_xml("Doc_0/Document.xml")},
      {"Doc_0/Document.xml",
       declaration() + "<ofd:Document xmlns:ofd=\"" + kOfdNs +
           "\"><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 297"
           "</ofd:PhysicalBox></ofd:PageArea>"
           "<ofd:PublicRes BaseLoc=\"Res\">PublicRes.xml</ofd:PublicRes>"
           "<ofd:PublicRes BaseLoc=\"Res2\">PublicRes2.xml</ofd:PublicRes>"
           "<ofd:DocumentRes BaseLoc=\"Res\">DocumentRes.xml</ofd:DocumentRes>"
           "</ofd:CommonData><ofd:Pages>"
           "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/></ofd:Pages>"
           "</ofd:Document>"},
      {"Doc_0/Pages/Page_0/Content.xml", page_xml()},
  });
  const ofd::Package package = ofd::Package::open_bytes(zip);
  REQUIRE(package.public_res_entries().size() == 2u);
  CHECK_EQ(package.public_res_entries()[0], std::string("Doc_0/Res/PublicRes.xml"));
  CHECK_EQ(package.public_res_entries()[1], std::string("Doc_0/Res2/PublicRes2.xml"));
  REQUIRE(package.document_res_entries().size() == 1u);
  CHECK_EQ(package.document_res_entries()[0], std::string("Doc_0/Res/DocumentRes.xml"));
}

TEST(package_reads_signatures_entry_from_ofd_xml) {
  const std::vector<std::byte> zip = make_zip({
      {"OFD.xml",
       declaration() + "<ofd:OFD xmlns:ofd=\"" + kOfdNs +
           "\"><ofd:DocBody><ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot>"
           "<ofd:Signatures>/Doc_0/Signs/Signatures.xml</ofd:Signatures>"
           "</ofd:DocBody></ofd:OFD>"},
      {"Doc_0/Document.xml",
       declaration() + "<ofd:Document xmlns:ofd=\"" + kOfdNs +
           "\"><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 297"
           "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>"
           "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/></ofd:Pages>"
           "</ofd:Document>"},
      {"Doc_0/Pages/Page_0/Content.xml", page_xml()},
  });
  const ofd::Package package = ofd::Package::open_bytes(zip);
  CHECK_EQ(std::string(package.signatures_entry()), std::string("Doc_0/Signs/Signatures.xml"));
}
