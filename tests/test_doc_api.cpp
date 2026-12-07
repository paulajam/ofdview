// Tests for the windowless document API and for the page path it shares with the control. The
// control's own case is in test_view.cpp: these cases never create a window, and the shared-path
// case reaches the seam the two faces meet at -- ofd::lay_out_page -- directly.

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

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
