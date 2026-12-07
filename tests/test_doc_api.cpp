// Tests for the windowless document API and for the page path it shares with the control. The
// control's own case is in test_view.cpp: these cases never create a window, and the shared-path
// case reaches the seam the two faces meet at -- ofd::lay_out_page -- directly.

#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "doc/doc_core.hpp"
#include "ofd/page_layout.hpp"
#include "ofd/package.hpp"
#include "ofd/resources.hpp"
#include "ofd_fixture.hpp"
#include "test_framework.hpp"

namespace {

// The one red shape a seal page needs to lay out to something with ink in it.
constexpr char kRedSeal[] =
    "<ofd:PathObject ID=\"1\" Boundary=\"0 0 30 20\" Data=\"M 0 0 L 30 0 L 30 20 L 0 20 Z\" "
    "Fill=\"true\" FillColor=\"255 0 0\"/>";

// One page package whose Document.xml declares `document_box` and whose page declares
// `page_box` of its own, with `content` inside its `ofd:Content`.
std::vector<std::byte> page_ofd(std::string_view document_box, std::string_view page_box,
                                std::string_view content) {
  const std::string declaration = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
  const std::string ns = "xmlns:ofd=\"http://www.ofdspec.org/2016\"";
  ofd::test::ZipWriter writer;
  writer.add("OFD.xml", declaration + "<ofd:OFD " + ns +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody><ofd:DocRoot>"
                             "Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             declaration + "<ofd:Document " + ns +
                 "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>" +
                 std::string(document_box) + "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData>"
                 "<ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                 "</ofd:Pages></ofd:Document>");
  writer.add("Doc_0/Pages/Page_0/Content.xml",
             declaration + "<ofd:Page " + ns + "><ofd:Area><ofd:PhysicalBox>" +
                 std::string(page_box) + "</ofd:PhysicalBox></ofd:Area><ofd:Content>" +
                 std::string(content) + "</ofd:Content></ofd:Page>");
  return writer.finish();
}

// The backend request every case that does not care about the rasteriser makes: whatever the
// machine can make, Direct2D first.
ofd::doc::BackendRequest any_backend() {
  ofd::doc::BackendRequest request;
  request.kind = ofd::render::BackendKind::Direct2D;
  request.allow_fallback = true;
  return request;
}

}  // namespace

TEST(shared_path_lays_out_a_page_and_its_seal) {
  // One page, one stamp on it: the seam both the control and the document API go through.
  const std::vector<std::byte> bytes =
      ofd::test::make_sealed_ofd(kRedSeal, "90 8 30 20");
  ofd::Package package = ofd::Package::open_bytes(ofd::test::copy_bytes(bytes));
  const ofd::ResourceSet resources = ofd::load_resources(package);
  const ofd::SealSet seals = ofd::load_seals(package);
  REQUIRE(seals.stamps.size() == std::size_t{1});
  CHECK_EQ(seals.stamps[0].page_id, std::string("1"));

  std::string report;
  const ofd::DisplayList list = ofd::lay_out_page(package, resources, seals, 0, &report);
  CHECK(list.width_dip > 0.0f);
  CHECK(list.height_dip > 0.0f);
  CHECK_EQ(report, std::string());
  CHECK(!list.items.empty());
}

TEST(doc_page_size_is_points) {
  // pdfium's unit: a 210 x 297 mm page is 595.28 x 841.89 points.
  const std::vector<std::byte> bytes = page_ofd("0 0 210 297", "0 0 210 297", "");
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes), any_backend());
  REQUIRE(document != nullptr);
  CHECK_EQ(document->page_count(), 1);

  double width_pt = 0.0;
  double height_pt = 0.0;
  document->page_size_pt(0, &width_pt, &height_pt);
  CHECK(std::fabs(width_pt - 210.0 * 72.0 / 25.4) < 0.01);
  CHECK(std::fabs(height_pt - 297.0 * 72.0 / 25.4) < 0.01);
}

TEST(doc_page_size_reads_the_page_box_not_the_document_page_area) {
  // The page's own PhysicalBox is the box the paint fills, so it is the box the size is about:
  // Document.xml's PageArea says 210 x 297, the page says 100 x 50.
  const std::vector<std::byte> bytes = page_ofd("0 0 210 297", "0 0 100 50", "");
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes), any_backend());
  REQUIRE(document != nullptr);

  double width_pt = 0.0;
  double height_pt = 0.0;
  document->page_size_pt(0, &width_pt, &height_pt);
  CHECK(std::fabs(width_pt - 100.0 * 72.0 / 25.4) < 0.01);
  CHECK(std::fabs(height_pt - 50.0 * 72.0 / 25.4) < 0.01);
}

TEST(doc_open_distinguishes_an_unreadable_file_from_a_bad_package) {
  CHECK(ofd::test::throws<ofd::doc::DocOpenError>(
      [] { ofd::doc::DocCore::open_path(L"no such file.ofd", any_backend()); }));
  CHECK(ofd::test::throws<ofd::PackageError>([] {
    ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(ofd::test::as_bytes("nope")),
                                  any_backend());
  }));
}

TEST(doc_open_reads_a_file) {
  const std::filesystem::path directory = std::filesystem::temp_directory_path();
  const std::filesystem::path file = directory / L"ofdview_doc_open_test.ofd";
  const std::vector<std::byte> bytes = page_ofd("0 0 210 297", "0 0 210 297", "");
  {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    REQUIRE(static_cast<bool>(out));
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    REQUIRE(static_cast<bool>(out));
  }

  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_path(file.wstring(), any_backend());
  REQUIRE(document != nullptr);
  CHECK_EQ(document->page_count(), 1);
  CHECK(document->backend_kind() == ofd::render::BackendKind::Direct2D ||
        document->backend_kind() == ofd::render::BackendKind::GdiPlus);
  std::error_code ignored;
  std::filesystem::remove(file, ignored);
}
