// Tests for the windowless document API and for the page path it shares with the control. The
// control's own case is in test_view.cpp: these cases never create a window, and the shared-path
// case reaches the seam the two faces meet at -- ofd::lay_out_page -- directly.

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "doc/doc_core.hpp"
#include "ofdview/ofdview.h"
#include "ofd/page_layout.hpp"
#include "ofd/package.hpp"
#include "ofd/resources.hpp"
#include "ofd_fixture.hpp"
#include "test_framework.hpp"
#include "view/view_internal.hpp"
#include "window_host.hpp"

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

// A page whose left half is black -- millimetres in, pixels out -- so a render can be asked
// about its ink, its paper and, after a quarter turn, which half of the box the ink landed in.
constexpr char kLeftHalfPage[] =
    "<ofd:Layer>"
    "<ofd:PathObject ID=\"1\" Boundary=\"0 0 50 50\" Fill=\"true\" FillColor=\"#000000\" "
    "Data=\"M 0 0 L 50 0 L 50 50 L 0 50 Z\"/>"
    "</ofd:Layer>";

constexpr std::uint32_t kInk = 0xFF000000u;       // opaque black, premultiplied BGRA
constexpr std::uint32_t kPaper = 0xFFFFFFFFu;     // opaque white
constexpr std::uint32_t kSentinel = 0xFF00FF00u;  // opaque green: what a render must not touch
constexpr std::uint8_t kPadding = 0xCD;           // the same, for the bytes between two rows

// A surface over a buffer of the test's own: every pixel is the sentinel, and so is every byte of
// the padding a stride leaves, so "left as it was" is a comparison of pixels.
struct OwnedSurface {
  std::vector<std::uint8_t> bytes;
  ofd::doc::Surface view;
};

OwnedSurface make_surface(int width, int height, int padding) {
  OwnedSurface owned;
  owned.view.width = width;
  owned.view.height = height;
  owned.view.stride = width * 4 + padding;
  owned.bytes.assign(static_cast<std::size_t>(owned.view.stride) *
                         static_cast<std::size_t>(height),
                     kPadding);
  owned.view.pixels = owned.bytes.data();
  for (int y = 0; y < height; ++y) {
    auto* row = reinterpret_cast<std::uint32_t*>(
        owned.bytes.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(owned.view.stride));
    for (int x = 0; x < width; ++x) {
      row[x] = kSentinel;
    }
  }
  return owned;
}

// One word of the surface, in the 0xAARRGGBB order the pixel layout stores.
std::uint32_t pixel_of(const ofd::doc::Surface& surface, int x, int y) {
  std::uint32_t word = 0;
  std::memcpy(&word,
              surface.pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(surface.stride) +
                  static_cast<std::size_t>(x) * 4,
              sizeof word);
  return word;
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

TEST(doc_render_draws_the_ink_and_the_paper_and_nothing_beyond_the_box) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes), any_backend());
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  OwnedSurface owned = make_surface(128, 128, 0);
  std::string error;
  REQUIRE(ofd::doc::render_surface(*document, page, owned.view, 0, 0, 100, 50, 0, &error));
  CHECK_EQ(error, std::string());

  // 100 x 50 mm at a 100 x 50 pixel box is one pixel per millimetre: the left half is the ink,
  // the right half is the paper the page is cleared to.
  CHECK_EQ(pixel_of(owned.view, 25, 25), kInk);
  CHECK_EQ(pixel_of(owned.view, 75, 25), kPaper);
  // Outside the box the caller's own pixels are still there.
  CHECK_EQ(pixel_of(owned.view, 110, 100), kSentinel);
  CHECK_EQ(pixel_of(owned.view, 25, 60), kSentinel);
}

TEST(doc_render_respects_a_padded_stride_and_the_box_origin) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes), any_backend());
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  // 20 x 10 pixels over a page 100 x 50 mm wide: one pixel per 5 mm, so the left half's ink is the
  // box's left 10 columns.
  OwnedSurface owned = make_surface(64, 64, 16);
  std::string error;
  REQUIRE(ofd::doc::render_surface(*document, page, owned.view, 10, 7, 20, 10, 0, &error));

  // The box's columns 0-9 are the page's left half -- the ink -- and 10-19 its paper.
  CHECK_EQ(pixel_of(owned.view, 10, 7), kInk);
  CHECK_EQ(pixel_of(owned.view, 19, 7), kInk);
  CHECK_EQ(pixel_of(owned.view, 20, 7), kPaper);
  CHECK_EQ(pixel_of(owned.view, 29, 16), kPaper);
  CHECK_EQ(pixel_of(owned.view, 9, 7), kSentinel);
  CHECK_EQ(pixel_of(owned.view, 10, 6), kSentinel);
  CHECK_EQ(pixel_of(owned.view, 30, 7), kSentinel);
  CHECK_EQ(pixel_of(owned.view, 10, 17), kSentinel);

  // The padding between two rows is the test's bytes, not the renderer's.
  bool untouched = true;
  for (int y = 0; y < owned.view.height; ++y) {
    const std::uint8_t* row =
        owned.view.pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(owned.view.stride);
    for (int x = owned.view.width * 4; x < owned.view.stride; ++x) {
      if (row[x] != kPadding) {
        untouched = false;
      }
    }
  }
  CHECK(untouched);
}

TEST(doc_render_clips_a_box_that_runs_off_the_surface) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes), any_backend());
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  OwnedSurface owned = make_surface(32, 32, 0);
  std::string error;
  // A box 100 x 50 pixels at (-20, -10): its top-left corner is off the surface, and what fits is
  // drawn. Source (20, 10) lands on the surface's (0, 0) and is ink; source (65, 40) is paper.
  REQUIRE(ofd::doc::render_surface(*document, page, owned.view, -20, -10, 100, 50, 0, &error));
  CHECK_EQ(pixel_of(owned.view, 0, 0), kInk);
  CHECK_EQ(pixel_of(owned.view, 10, 0), kInk);
  // Destination (29, 0) is source (49, 10): still the page's left half, and ink.
  CHECK_EQ(pixel_of(owned.view, 29, 0), kInk);
  // The surface's last column is destination 31, which is source 51: the page's right half, and
  // paper -- so the clip did not stop a column early.
  CHECK_EQ(pixel_of(owned.view, 31, 20), kPaper);
  CHECK_EQ(pixel_of(owned.view, 31, 0), kPaper);
}

TEST(doc_render_refuses_a_box_with_no_size) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes), any_backend());
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  OwnedSurface owned = make_surface(16, 16, 0);
  std::string error;
  CHECK(!ofd::doc::render_surface(*document, page, owned.view, 0, 0, 0, 10, 0, &error));
  CHECK_EQ(error, std::string("the box has no area"));
  CHECK_EQ(pixel_of(owned.view, 0, 0), kSentinel);
}

TEST(doc_render_rotates_clockwise_by_a_quarter) {
  // 100 x 50 mm turned 90 degrees is 50 x 100: the box is the rotated page, so the fit is the
  // rotated fit. The ink was the page's left half and is now the top half of the box.
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes), any_backend());
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  OwnedSurface owned = make_surface(64, 128, 0);
  std::string error;
  REQUIRE(ofd::doc::render_surface(*document, page, owned.view, 0, 0, 50, 100, 90, &error));
  CHECK_EQ(pixel_of(owned.view, 25, 10), kInk);
  CHECK_EQ(pixel_of(owned.view, 25, 90), kPaper);
  CHECK_EQ(pixel_of(owned.view, 55, 50), kSentinel);

  // A half turn puts the ink on the right and a three-quarter turn on the bottom.
  OwnedSurface half = make_surface(128, 64, 0);
  REQUIRE(ofd::doc::render_surface(*document, page, half.view, 0, 0, 100, 50, 180, &error));
  CHECK_EQ(pixel_of(half.view, 25, 25), kPaper);
  CHECK_EQ(pixel_of(half.view, 75, 25), kInk);

  OwnedSurface three_quarters = make_surface(64, 128, 0);
  REQUIRE(ofd::doc::render_surface(*document, page, three_quarters.view, 0, 0, 50, 100, 270, &error));
  CHECK_EQ(pixel_of(three_quarters.view, 25, 10), kPaper);
  CHECK_EQ(pixel_of(three_quarters.view, 25, 90), kInk);
}

TEST(doc_render_refuses_a_rotation_that_is_not_a_quarter) {
  const std::vector<std::byte> bytes = page_ofd("0 0 100 50", "0 0 100 50", kLeftHalfPage);
  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_memory(ofd::test::copy_bytes(bytes), any_backend());
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};

  OwnedSurface owned = make_surface(32, 32, 0);
  std::string error;
  CHECK(!ofd::doc::render_surface(*document, page, owned.view, 0, 0, 32, 32, 45, &error));
  CHECK_EQ(error, std::string("rotate must be 0, 90, 180 or 270"));
  CHECK_EQ(pixel_of(owned.view, 0, 0), kSentinel);
}

TEST(doc_render_matches_the_control_export) {
  // The promise the two faces are one page path: the control's own export of a page and this
  // API's render of it are the same pixels, at the same scale, on the same backend.
  const std::vector<std::byte> bytes = ofd::test::make_page_ofd(kLeftHalfPage, 100.0f, 50.0f);
  const std::filesystem::path file =
      std::filesystem::temp_directory_path() / L"ofdview_doc_matches_control.ofd";
  {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    REQUIRE(static_cast<bool>(out));
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  }

  ofd::test::MessageWindow host;
  ofd_view* view = nullptr;
  REQUIRE(ofd_view_create(host.get(), nullptr, &view) == OFD_OK);
  REQUIRE(view != nullptr);
  ofd::ui::core_of(view)->on_dpi_changed(96, 800, 600);
  REQUIRE(ofd_view_open(view, file.wstring().c_str()) == OFD_OK);

  ofd_bitmap exported{};
  REQUIRE(ofd_view_render_to_bitmap(view, 0, 1.0f, &exported) == OFD_OK);

  std::unique_ptr<ofd::doc::DocCore> document =
      ofd::doc::DocCore::open_path(file.wstring(), any_backend());
  REQUIRE(document != nullptr);
  ofd::doc::PageCore page{document.get(), 0};
  OwnedSurface owned =
      make_surface(static_cast<int>(exported.width), static_cast<int>(exported.height), 0);
  std::string error;
  REQUIRE(ofd::doc::render_surface(*document, page, owned.view, 0, 0,
                                   static_cast<int>(exported.width),
                                   static_cast<int>(exported.height), 0, &error));

  // The same size, and the same bytes: the two faces are one page path and one backend, so the
  // page the control exports and the page this API draws cannot differ.
  std::string mismatch;
  if (owned.view.width != static_cast<int>(exported.width) ||
      owned.view.height != static_cast<int>(exported.height)) {
    mismatch = "the control exported " + std::to_string(exported.width) + " x " +
               std::to_string(exported.height) + ", this API drew " +
               std::to_string(owned.view.width) + " x " + std::to_string(owned.view.height);
  } else {
    int worst = 0;
    int differing = 0;
    for (int y = 0; y < owned.view.height; ++y) {
      for (int x = 0; x < owned.view.width; ++x) {
        const std::uint8_t* theirs =
            exported.pixels + static_cast<std::size_t>(y) * exported.stride + x * 4;
        const std::uint8_t* ours =
            owned.view.pixels + static_cast<std::size_t>(y) * static_cast<std::size_t>(owned.view.stride) +
            x * 4;
        int delta = 0;
        for (int channel = 0; channel < 4; ++channel) {
          delta = std::max(delta, std::abs(static_cast<int>(theirs[channel]) -
                                            static_cast<int>(ours[channel])));
        }
        worst = std::max(worst, delta);
        if (delta != 0) {
          ++differing;
        }
      }
    }
    if (worst > 0) {
      mismatch = "the worst channel differs by " + std::to_string(worst) + " over " +
                 std::to_string(differing) + " pixels";
    }
  }
  CHECK_EQ(mismatch, std::string());

  ofd_view_destroy(view);
  ofd_view_free_bitmap(&exported);
  std::error_code ignored;
  std::filesystem::remove(file, ignored);
}
