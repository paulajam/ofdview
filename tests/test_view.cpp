// Tests for the Win32 control shell: the window it makes, the state open/fit/zoom leave
// behind, and the pixels it paints. Everything runs headless -- the control is a child of a
// WS_POPUP window that is never shown -- and every assertion is either on a value the API
// reports or on an offscreen render of the same page.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <variant>
#include <vector>

#include <wrl/client.h>

#include "ofd/units.hpp"
#include "ofd_fixture.hpp"
#include "ofdview/ofdview.h"
#include "pixel.hpp"
#include "test_framework.hpp"
#include "view/view_internal.hpp"

namespace {

using ofd::ui::ViewCore;

constexpr wchar_t kHostClassName[] = L"OfdViewTestHost";

// A page with three filled rectangles on it and no text: geometry only, so the control's device
// and the offscreen harness's device have nothing but the Direct2D rasteriser to disagree
// about when the two renders are compared pixel by pixel.
constexpr char kRectPageContent[] =
    "<ofd:Layer>"
    "<ofd:PathObject ID=\"1\" Boundary=\"10 10 40 40\" FillColor=\"#FF0000\" "
    "Data=\"M 10 10 L 50 10 L 50 50 L 10 50 Z\"/>"
    "<ofd:PathObject ID=\"2\" Boundary=\"60 10 40 40\" FillColor=\"#0000FF\" "
    "Data=\"M 60 10 L 100 10 L 100 50 L 60 50 Z\"/>"
    "<ofd:PathObject ID=\"3\" Boundary=\"10 60 90 8\" FillColor=\"#000000\" "
    "Data=\"M 10 60 L 100 60 L 100 68 L 10 68 Z\"/>"
    "</ofd:Layer>";

// The parent every view in this file is created in. A WS_POPUP window needs no desktop, and the
// control's own messages still arrive because they are sent to its window.
class MessageWindow {
 public:
  // A host that is really shown -- off the edge of the desktop, without taking focus -- is what
  // a test needs when it wants to see a window's update region: Windows only accumulates one
  // for a window it considers visible. Every other test keeps the host hidden.
  explicit MessageWindow(bool visible) {
    if (!register_class()) {
      return;
    }
    const DWORD style = visible ? WS_POPUP | WS_VISIBLE : WS_POPUP;
    const DWORD ex_style = visible ? WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE : 0;
    const int origin = visible ? -32000 : 0;
    hwnd_ = ::CreateWindowExW(ex_style, kHostClassName, L"", style, origin, origin, 1024, 768,
                              nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
  }

  MessageWindow() : MessageWindow(false) {}

  ~MessageWindow() { destroy(); }

  MessageWindow(const MessageWindow&) = delete;
  MessageWindow& operator=(const MessageWindow&) = delete;

  HWND get() const noexcept { return hwnd_; }

  // Destroys the host window the way the host itself would, which takes the control's window
  // with it.
  void destroy() noexcept {
    if (hwnd_ != nullptr) {
      ::DestroyWindow(hwnd_);
      hwnd_ = nullptr;
    }
  }

 private:
  // The class is the process's, not the test's: register it once.
  static bool register_class() {
    static const bool registered = [] {
      WNDCLASSEXW window_class{};
      window_class.cbSize = sizeof window_class;
      window_class.lpfnWndProc = ::DefWindowProcW;
      window_class.hInstance = ::GetModuleHandleW(nullptr);
      window_class.lpszClassName = kHostClassName;
      return ::RegisterClassExW(&window_class) != 0 ||
             ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    return registered;
  }

  HWND hwnd_{nullptr};
};

// A package written to a temporary file, because ofd_view_open takes a path: the bytes a test
// builds have to reach the disk. Removed again when the test ends.
class TemporaryPackage {
 public:
  explicit TemporaryPackage(std::vector<std::byte> bytes) {
    static int counter = 0;
    std::error_code error;
    path_ = std::filesystem::temp_directory_path(error) /
            ("ofdview_view_" + std::to_string(::GetCurrentProcessId()) + "_" +
             std::to_string(++counter) + ".ofd");
    wide_path_ = path_.wstring();
    std::ofstream file(path_, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  }

  ~TemporaryPackage() {
    std::error_code error;
    std::filesystem::remove(path_, error);
  }

  TemporaryPackage(const TemporaryPackage&) = delete;
  TemporaryPackage& operator=(const TemporaryPackage&) = delete;

  const wchar_t* path() const noexcept { return wide_path_.c_str(); }

 private:
  std::filesystem::path path_;
  std::wstring wide_path_;
};

// A ZIP container whose Document.xml is not well formed: the file is readable, and it is not
// an OFD package. What a truncated or hand-edited package looks like.
std::vector<std::byte> make_malformed_ofd() {
  ofd::test::ZipWriter writer;
  writer.add("OFD.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?><ofd:OFD "
             "xmlns:ofd=\"http://www.ofdspec.org/2016\" DocType=\"OFD\" Version=\"1.0\">"
             "<ofd:DocBody><ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody>"
             "</ofd:OFD>");
  writer.add("Doc_0/Document.xml",
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?><ofd:Document "
             "xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Pages>");
  return writer.finish();
}

// The control, destroyed with the test that made it.
class View {
 public:
  explicit View(HWND parent, const ofd_view_options* options = nullptr) {
    static_cast<void>(ofd_view_create(parent, options, &view_));
  }

  ~View() { ofd_view_destroy(view_); }

  View(const View&) = delete;
  View& operator=(const View&) = delete;

  ofd_view* get() const noexcept { return view_; }
  ViewCore* core() const noexcept { return ofd::ui::core_of(view_); }

  // Sizes the control the way a host would, which is what makes WM_SIZE arrive.
  void resize(int width, int height) {
    ::MoveWindow(ofd_view_hwnd(view_), 0, 0, width, height, FALSE);
  }

 private:
  ofd_view* view_{nullptr};
};

// One rendered page, with the same byte layout render_page_to_bitmap reports.
struct PageBitmap {
  int width{0};
  int height{0};
  int stride{0};
  std::vector<std::uint8_t> pixels;

  const std::uint8_t* at(int x, int y) const {
    if (x < 0 || y < 0 || x >= width || y >= height || stride <= 0) {
      return nullptr;
    }
    return pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride) +
           static_cast<std::size_t>(x) * 4;
  }
};

// Renders one page of the control offscreen, reporting whether it produced a bitmap at all.
bool render_page(const View& view, int page, float zoom, PageBitmap* out) {
  out->pixels.clear();
  return ofd::ui::render_page_to_bitmap(*view.core(), page, zoom, &out->width, &out->height,
                                        &out->stride, &out->pixels);
}

}  // namespace

TEST(view_create_child_of_message_window) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  ofd_view* view = nullptr;
  REQUIRE(ofd_view_create(host.get(), nullptr, &view) == OFD_OK);
  REQUIRE(view != nullptr);

  const HWND control = ofd_view_hwnd(view);
  REQUIRE(control != nullptr);
  CHECK(IsWindow(control) != FALSE);
  CHECK_EQ(GetParent(control), host.get());
  wchar_t class_name[64] = {};
  REQUIRE(::GetClassNameW(control, class_name, 64) > 0);
  CHECK(std::wcscmp(class_name, L"OfdViewControl") == 0);

  // A control without a document reports nothing rather than failing.
  CHECK_EQ(ofd_view_page_count(view), 0);
  CHECK_EQ(ofd_view_current_page(view), 0);
  CHECK_EQ(ofd_view_zoom(view), 1.0f);

  ofd_view_destroy(view);
  CHECK(IsWindow(control) == FALSE);

  // A caller that knows only the first field of the options still gets the defaults for the
  // rest: struct_size says where its copy of the structure ends.
  ofd_view_options partial{};
  partial.struct_size = static_cast<std::uint32_t>(offsetof(ofd_view_options, background_argb));
  ofd_view* second = nullptr;
  CHECK_EQ(ofd_view_create(host.get(), &partial, &second), OFD_OK);
  CHECK(second != nullptr);
  ofd_view_destroy(second);

  // Bad arguments come back as a status: no exception, no partial view.
  CHECK_EQ(ofd_view_create(host.get(), nullptr, nullptr), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_create(nullptr, nullptr, &second), OFD_E_INVALID_ARG);
  CHECK(second == nullptr);
}

TEST(view_destroy_after_host_destroys_window) {
  MessageWindow host;
  REQUIRE(host.get() != nullptr);

  ofd_view* view = nullptr;
  REQUIRE(ofd_view_create(host.get(), nullptr, &view) == OFD_OK);
  REQUIRE(view != nullptr);
  const HWND control = ofd_view_hwnd(view);
  REQUIRE(control != nullptr);

  // The ordinary way a control dies: the host destroys its frame, and Windows destroys the
  // child window with it. Nothing calls ofd_view_destroy first.
  host.destroy();
  CHECK(IsWindow(control) == FALSE);

  // The handle has to survive its window: the API is still the host's to call, and it answers
  // from state that outlived the window instead of from freed memory.
  CHECK(ofd_view_hwnd(view) == nullptr);
  CHECK_EQ(ofd_view_page_count(view), 0);
  CHECK_EQ(ofd_view_current_page(view), 0);
  CHECK_EQ(ofd_view_zoom(view), 1.0f);
  CHECK(ofd::ui::core_of(view)->device == nullptr);  // nothing device-bound outlives the window

  // And destroying it now must free the core exactly once.
  ofd_view_destroy(view);
}

TEST(view_open_minimal_package_reports_pages) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(3, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  CHECK_EQ(ofd_view_page_count(view.get()), 3);
  CHECK_EQ(ofd_view_current_page(view.get()), 0);

  CHECK_EQ(ofd_view_go_to_page(view.get(), 2), OFD_OK);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);
  // A page the document does not have leaves the current one alone.
  CHECK_EQ(ofd_view_go_to_page(view.get(), 3), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);
  CHECK_EQ(ofd_view_go_to_page(view.get(), -1), OFD_E_INVALID_ARG);
  CHECK_EQ(ofd_view_current_page(view.get()), 2);

  ofd_view_set_zoom(view.get(), 2.0f);
  ofd_view_close(view.get());
  CHECK_EQ(ofd_view_page_count(view.get()), 0);
  CHECK_EQ(ofd_view_current_page(view.get()), 0);
  // Closing leaves nothing of the old document behind, the zoom included.
  CHECK_EQ(ofd_view_zoom(view.get()), 1.0f);
}

TEST(view_fit_width_uses_client_width) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  view.resize(800, 600);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_WIDTH) == OFD_OK);

  PageBitmap painted;
  REQUIRE(render_page(view, 0, ofd_view_zoom(view.get()), &painted));
  // The page is as wide as the client area in pixels, whatever DPI the control measures at: the
  // fit is computed in DIP and the render puts it back into pixels at that DPI.
  CHECK(std::abs(painted.width - 800) <= 1);
  CHECK(painted.height > 0);
}

TEST(view_zoom_clamped) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  ofd_view_set_zoom(view.get(), 100.0f);
  CHECK_EQ(ofd_view_zoom(view.get()), 8.0f);
  CHECK(ofd_view_zoom(view.get()) <= 8.0f);
  ofd_view_set_zoom(view.get(), 0.001f);
  CHECK_EQ(ofd_view_zoom(view.get()), 0.1f);
  CHECK(ofd_view_zoom(view.get()) >= 0.1f);
  // A zoom a host sets is not rescaled by a resize afterwards.
  ofd_view_set_zoom(view.get(), 2.0f);
  view.resize(400, 400);
  CHECK_EQ(ofd_view_zoom(view.get()), 2.0f);
}

TEST(view_render_matches_offscreen_render) {
  MessageWindow host;
  ofd_view_options options{};
  options.struct_size = static_cast<std::uint32_t>(sizeof options);
  options.background_argb = 0xFFFFFFFFu;  // the white the offscreen harness clears to
  options.page_gap_dip = 12;
  View view(host.get(), &options);
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_page_ofd(kRectPageContent));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);
  // 96 DPI, so one DIP is one pixel and the control's scale is exactly the harness's.
  view.core()->on_dpi_changed(96, 400, 400);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_ACTUAL) == OFD_OK);

  const ofd::DisplayList& list = view.core()->page_list(0);
  REQUIRE(list.items.size() == std::size_t{3});

  PageBitmap painted;
  REQUIRE(render_page(view, 0, ofd_view_zoom(view.get()), &painted));
  const ofd::test::Bitmap reference =
      ofd::test::render_display_list(list, ofd_view_zoom(view.get()));
  REQUIRE(painted.width == reference.w);
  REQUIRE(painted.height == reference.h);

  // The same page through two devices has to agree to within the harness tolerance.
  int mismatched = 0;
  for (int y = 0; y < reference.h; ++y) {
    for (int x = 0; x < reference.w; ++x) {
      const std::uint8_t* const control_pixel = painted.at(x, y);
      const std::uint8_t* const harness_pixel = reference.at(x, y);
      if (control_pixel == nullptr || harness_pixel == nullptr) {
        ++mismatched;
        continue;
      }
      for (int channel = 0; channel < 3; ++channel) {
        if (std::abs(static_cast<int>(control_pixel[channel]) -
                     static_cast<int>(harness_pixel[channel])) > 2) {
          ++mismatched;
          break;
        }
      }
    }
  }
  CHECK_EQ(mismatched, 0);
  // Two blank images would also match: the page has to carry the ink the fixture put on it.
  CHECK(ofd::test::count_pixels_near(reference, 255, 0, 0, 2) > 0);
  CHECK(ofd::test::count_pixels_near(reference, 255, 255, 255, 0) > 0);
}

TEST(view_dpi_150_scales_correctly) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(800, 600);
  REQUIRE(ofd_view_fit(view.get(), OFD_FIT_ACTUAL) == OFD_OK);

  // 96 DPI: one DIP is one pixel.
  view.core()->on_dpi_changed(96, 800, 600);
  PageBitmap at_96;
  REQUIRE(render_page(view, 0, ofd_view_zoom(view.get()), &at_96));

  // 150%: the same page at the same zoom is 1.5 times as wide in pixels, which is the whole
  // point of measuring the page in DIP.
  view.core()->on_dpi_changed(144, 800, 600);
  PageBitmap at_150;
  REQUIRE(render_page(view, 0, ofd_view_zoom(view.get()), &at_150));

  CHECK_EQ(ofd_view_zoom(view.get()), 1.0f);  // a DPI change must not undo an actual-size view
  const float page_width_dip = view.core()->page_list(0).width_dip;
  CHECK(std::abs(at_96.width - static_cast<int>(std::lround(page_width_dip))) <= 1);
  CHECK(std::abs(at_150.width - static_cast<int>(std::lround(page_width_dip * 1.5f))) <= 1);
  CHECK(std::abs(at_150.height * 2 - at_96.height * 3) <= 2);
}

TEST(view_forwarded_dpi_change_moves_no_window) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 300);
  view.core()->on_dpi_changed(96, 400, 300);

  RECT before{};
  REQUIRE(::GetWindowRect(ofd_view_hwnd(view.get()), &before) != FALSE);

  // A host forwards WM_DPICHANGED to the control, as the README asks of a host that wants the
  // new DPI to arrive at once. The message carries the rectangle the *system* suggests for the
  // window it was sent to -- the host's own frame -- so a control that moved itself onto it
  // would jump out of the host's layout. The control takes the DPI and nothing else.
  RECT suggested{0, 0, 640, 480};
  ::SendMessage(ofd_view_hwnd(view.get()), WM_DPICHANGED, MAKEWPARAM(144, 144),
                reinterpret_cast<LPARAM>(&suggested));

  RECT after{};
  REQUIRE(::GetWindowRect(ofd_view_hwnd(view.get()), &after) != FALSE);
  CHECK_EQ(after.left, before.left);
  CHECK_EQ(after.top, before.top);
  CHECK_EQ(after.right, before.right);
  CHECK_EQ(after.bottom, before.bottom);
  // The DPI itself did arrive: the control scales its pages by it.
  CHECK_EQ(view.core()->dpi, 144u);
  CHECK_EQ(view.core()->dpi_scale(), 1.5f);
}

TEST(view_device_lost_recreates_target) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_page_ofd(kRectPageContent));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);
  view.core()->on_dpi_changed(96, 400, 400);

  // A frame that paints for real, driven the way the host drives it: WM_PAINT in, a swap chain
  // and its target out. The relayout a resize runs has laid the page on show out already, so the
  // cache is emptied first: a cached page after the frame proves the frame went through the
  // pages rather than merely opening a swap chain.
  view.core()->page_cache.clear();
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  REQUIRE(view.core()->last_error.empty());
  REQUIRE(view.core()->swap_chain != nullptr);
  REQUIRE(view.core()->device != nullptr);
  REQUIRE(view.core()->page_cache.size() == std::size_t{1});
  CHECK_EQ(view.core()->page_cache.front().index, 0);

  // Holding the old context alive keeps the allocator from handing the same address to the
  // rebuilt device, so "a different context" is a real assertion and not a coincidence.
  Microsoft::WRL::ComPtr<ID2D1DeviceContext> previous = view.core()->device->context();

  // A device reset ends the frame with D2DERR_RECREATE_TARGET; the control has to rebuild the
  // device, the font provider, the image cache and the swap chain, then paint again.
  view.core()->inject_paint_failure = D2DERR_RECREATE_TARGET;
  view.core()->on_paint();

  CHECK(view.core()->last_error.empty());
  REQUIRE(view.core()->device != nullptr);
  CHECK(view.core()->device->context() != previous.Get());
  CHECK(view.core()->swap_chain != nullptr);

  // The rebuilt device paints the same page, and it still matches the offscreen harness.
  // The laid-out page survives the device change: a display list holds no device resources.
  CHECK(view.core()->page_cache.size() == std::size_t{1});
  PageBitmap painted;
  REQUIRE(render_page(view, 0, 1.0f, &painted));
  const ofd::test::Bitmap reference = ofd::test::render_display_list(view.core()->page_list(0), 1.0f);
  CHECK_EQ(painted.width, reference.w);
  CHECK_EQ(painted.height, reference.h);
}

TEST(view_open_missing_file_sets_last_error) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const std::filesystem::path missing =
      std::filesystem::temp_directory_path() / L"ofdview_view_no_such_package.ofd";
  CHECK_EQ(ofd_view_open(view.get(), missing.wstring().c_str()), OFD_E_OPEN_FAILED);
  const char* const message = ofd_view_last_error(view.get());
  REQUIRE(message != nullptr);
  CHECK(std::strlen(message) > 0);
  // Nothing was opened, so the control still reports an empty document.
  CHECK_EQ(ofd_view_page_count(view.get()), 0);
  CHECK_EQ(ofd_view_current_page(view.get()), 0);
}

TEST(view_open_malformed_package_reports_parse_failed) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  // Read, and not an OFD package: no ZIP container at all.
  const TemporaryPackage garbage(
      ofd::test::copy_bytes(ofd::test::as_bytes("this file is not an OFD package")));
  CHECK_EQ(ofd_view_open(view.get(), garbage.path()), OFD_E_PARSE_FAILED);
  REQUIRE(ofd_view_last_error(view.get()) != nullptr);
  CHECK(std::strlen(ofd_view_last_error(view.get())) > 0);
  CHECK_EQ(ofd_view_page_count(view.get()), 0);

  // Read, a ZIP container, and structurally invalid inside: Document.xml is not well formed.
  const TemporaryPackage malformed(make_malformed_ofd());
  CHECK_EQ(ofd_view_open(view.get(), malformed.path()), OFD_E_PARSE_FAILED);
  REQUIRE(ofd_view_last_error(view.get()) != nullptr);
  CHECK(std::strlen(ofd_view_last_error(view.get())) > 0);
  CHECK_EQ(ofd_view_page_count(view.get()), 0);

  // The distinction is the point: the same control still opens a package that is one.
  const TemporaryPackage good(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  CHECK_EQ(ofd_view_open(view.get(), good.path()), OFD_OK);
  CHECK_EQ(ofd_view_page_count(view.get()), 1);
}

TEST(view_device_loss_codes) {
  // The three results a disappearing device comes back with, and the failures that are not
  // one: a paint that fails with the latter must not throw the device away.
  CHECK(ofd::ui::is_device_lost(D2DERR_RECREATE_TARGET));
  CHECK(ofd::ui::is_device_lost(DXGI_ERROR_DEVICE_REMOVED));
  CHECK(ofd::ui::is_device_lost(DXGI_ERROR_DEVICE_RESET));
  CHECK(!ofd::ui::is_device_lost(S_OK));
  CHECK(!ofd::ui::is_device_lost(E_FAIL));
  CHECK(!ofd::ui::is_device_lost(D2DERR_UNSUPPORTED_OPERATION));
}

TEST(view_failed_paint_asks_for_another_frame) {
  // A visible host, because an update region exists only while the window is visible and the
  // retry is exactly that: a region the control asked for again.
  MessageWindow host(true);
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  const TemporaryPackage package(ofd::test::make_page_ofd(kRectPageContent));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);
  view.resize(400, 400);

  // A frame that paints leaves nothing to retry.
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  REQUIRE(view.core()->last_error.empty());
  RECT dirty{};
  CHECK(::GetUpdateRect(view.core()->hwnd, &dirty, FALSE) == FALSE);

  // A failure that is not device loss: BeginPaint has already validated the region it was
  // handed, so the frame has to be asked for again or the client stays blank.
  view.core()->inject_paint_failure = E_FAIL;
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  CHECK(!view.core()->last_error.empty());
  CHECK(view.core()->paint_retry_pending);
  CHECK(::GetUpdateRect(view.core()->hwnd, &dirty, FALSE) != FALSE);

  // One more attempt, not a spin: the retry fails the same way, and a failure that never
  // clears does not ask for yet another frame.
  view.core()->inject_paint_failure = E_FAIL;
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  CHECK(::GetUpdateRect(view.core()->hwnd, &dirty, FALSE) == FALSE);

  // A frame that succeeds again leaves the control clean and asks for nothing.
  ::SendMessage(view.core()->hwnd, WM_PAINT, 0, 0);
  CHECK(!view.core()->paint_retry_pending);
  CHECK(!view.core()->paint_retry_requested);
  CHECK(::GetUpdateRect(view.core()->hwnd, &dirty, FALSE) == FALSE);
}

TEST(view_paints_the_seal_its_signature_carries) {
  // A signed document's stamp is not page content: the seal is a little OFD package embedded
  // in the signature's signed value, placed where the SignedInfo's StampAnnot says
  // (90 8 30 20 mm here). The page itself paints nothing, so any ink is the seal.
  const std::vector<std::byte> sealed = ofd::test::make_sealed_ofd(
      "<ofd:Layer><ofd:PathObject Boundary=\"1 1 28 18\" LineWidth=\"1\">"
      "<ofd:FillColor Value=\"255 0 0\" ColorSpace=\"5\"/>"
      "<ofd:AbbreviatedData>M 0 0 L 28 0 L 28 18 L 0 18 Z</ofd:AbbreviatedData>"
      "</ofd:PathObject></ofd:Layer>",
      "90 8 30 20", true);
  TemporaryPackage package(sealed);
  MessageWindow host;
  REQUIRE(host.get() != nullptr);
  View view(host.get());
  view.resize(800, 600);
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  PageBitmap bitmap;
  REQUIRE(render_page(view, 0, 1.0f, &bitmap));

  // The stamp covers x 90..120 mm and y 8..28 mm, an area the page itself leaves blank. The
  // middle of it must be red, and a corner of the page must stay white.
  const float scale = static_cast<float>(bitmap.width) / 210.0f;
  const auto at_mm = [&bitmap, scale](float x_mm, float y_mm) {
    return bitmap.at(static_cast<int>(x_mm * scale), static_cast<int>(y_mm * scale));
  };
  const std::uint8_t* inside = at_mm(100.0f, 18.0f);
  REQUIRE(inside != nullptr);
  CHECK(inside[2] > 200);
  CHECK(inside[1] < 60);
  CHECK(inside[0] < 60);
  const std::uint8_t* outside = at_mm(10.0f, 100.0f);
  REQUIRE(outside != nullptr);
  CHECK(outside[0] > 250);
  CHECK(outside[1] > 250);
  CHECK(outside[2] > 250);
}

TEST(view_paints_background_template_before_page_content) {
  MessageWindow host;
  View view(host.get());
  REQUIRE(view.get() != nullptr);

  // The page references template "2" without a ZOrder, which OFD reads as Background. The
  // template draws the horizontal line at y = 10 mm and the page's own content the one at
  // y = 0 mm, so the paint order the control lays out is readable from the two items.
  const TemporaryPackage package(ofd::test::make_template_ofd(
      "<ofd:Layer><ofd:PathObject ID=\"1\" Data=\"M 0 0 L 10 0\" "
      "StrokeColor=\"#FF0000\"/></ofd:Layer>",
      "<ofd:Layer><ofd:PathObject ID=\"2\" Data=\"M 0 10 L 10 10\" "
      "StrokeColor=\"#0000FF\"/></ofd:Layer>",
      ""));
  REQUIRE(ofd_view_open(view.get(), package.path()) == OFD_OK);

  const ofd::DisplayList& list = view.core()->page_list(0);
  REQUIRE(list.items.size() == std::size_t{2});
  const ofd::PathItem* template_item = std::get_if<ofd::PathItem>(&list.items[0]);
  const ofd::PathItem* page_item = std::get_if<ofd::PathItem>(&list.items[1]);
  REQUIRE(template_item != nullptr);
  REQUIRE(page_item != nullptr);
  CHECK_EQ(template_item->segs[0].x[1], ofd::mm_to_dip(10.0f));
  CHECK_EQ(page_item->segs[0].x[1], 0.0f);
}
