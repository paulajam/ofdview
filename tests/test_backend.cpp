// Tests for backend selection: which backend create() hands back for which request, and what a
// request it cannot satisfy reports. Nothing here paints; what a backend puts on a surface is
// what the pixel tests and the control's own tests assert on.

#include <memory>
#include <string>
#include <string_view>

#include "render/backend.hpp"
#include "test_framework.hpp"

namespace {

using ofd::render::Backend;
using ofd::render::BackendKind;
using ofd::render::create;
using ofd::render::set_backend_probe_for_testing;
using ofd::render::to_string;

// Refuses every backend for as long as it exists, and clears the probe however the test ends: a
// probe left in place would make every later create() in the run fail.
struct ProbeRefusal {
  ProbeRefusal() { set_backend_probe_for_testing(+[](BackendKind) { return false; }); }
  ProbeRefusal(const ProbeRefusal&) = delete;
  ProbeRefusal& operator=(const ProbeRefusal&) = delete;
  ~ProbeRefusal() { set_backend_probe_for_testing(nullptr); }
};

}  // namespace

TEST(backend_creates_direct2d) {
  std::string error;
  const std::unique_ptr<Backend> backend = create(BackendKind::Direct2D, false, &error);
  REQUIRE(backend != nullptr);
  CHECK(error.empty());
  CHECK(backend->kind() == BackendKind::Direct2D);
}

TEST(backend_explicit_gdiplus_is_unavailable_for_now) {
  // The GDI+ backend arrives with its own task; until then a host that asks for it is told so
  // rather than quietly given Direct2D.
  std::string error;
  const std::unique_ptr<Backend> backend = create(BackendKind::GdiPlus, true, &error);
  CHECK(backend == nullptr);
  CHECK(!error.empty());
}

TEST(backend_probe_can_refuse_direct2d) {
  const ProbeRefusal refused;
  std::string error;
  const std::unique_ptr<Backend> backend = create(BackendKind::Direct2D, false, &error);
  CHECK(backend == nullptr);
  CHECK(!error.empty());
}

TEST(backend_to_string_names_the_kinds) {
  CHECK_EQ(to_string(BackendKind::Direct2D), std::string_view{"direct2d"});
  CHECK_EQ(to_string(BackendKind::GdiPlus), std::string_view{"gdiplus"});
}
