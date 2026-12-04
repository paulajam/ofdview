#include "view/view_internal.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>

#include "ofd/content.hpp"
#include "ofd/layout.hpp"
#include "ofd/signature.hpp"
#include "ofd/path.hpp"
#include "ofd/units.hpp"

namespace ofd::ui {
namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kWindowClassName[] = L"OfdViewControl";
constexpr std::size_t kPageCacheLimit = 3;
// What a window without a usable DPI is measured at, and the DPI the device context works in.
constexpr UINT kBaseDpi = 96;
// How far one line of scroll is, in DIP. The control has no text size of its own to measure, so
// the line the system's wheel setting counts in is the nominal one every document viewer picks.
constexpr float kScrollLineDip = 16.0f;
// One wheel notch when the system asks for no line count at all -- no wheel settings read, or a
// line count of zero, which a mouse driver that scrolls nothing reports.
constexpr float kScrollNotchDip = 120.0f;
// One notch of the ctrl+wheel: enough of a step to see, small enough to stay on the same part of
// the page.
constexpr float kZoomPerNotch = 1.2f;

[[noreturn]] void throw_hresult(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  throw std::runtime_error(std::string(what) + " failed (HRESULT " + code + ')');
}

void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    throw_hresult(what, hr);
  }
}

std::string hresult_text(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  return std::string(what) + " failed (HRESULT " + code + ')';
}

// The display list carries 0xAARRGGBB; Direct2D wants the four components separately.
D2D1_COLOR_F color_from_argb(std::uint32_t argb) noexcept {
  return D2D1_COLOR_F{static_cast<float>((argb >> 16) & 0xFFu) / 255.0f,
                      static_cast<float>((argb >> 8) & 0xFFu) / 255.0f,
                      static_cast<float>(argb & 0xFFu) / 255.0f,
                      static_cast<float>((argb >> 24) & 0xFFu) / 255.0f};
}

UINT dpi_of(HWND hwnd) noexcept {
  const UINT dpi = hwnd != nullptr ? ::GetDpiForWindow(hwnd) : 0;
  return dpi != 0 ? dpi : kBaseDpi;
}

// The state these functions write is what the paint path reads, and a Win32 window belongs to
// the thread that created it, so the control is single-threaded like the window is. A view
// whose window is already gone has no thread left to check against.
void debug_assert_ui_thread(HWND hwnd) noexcept {
  assert(hwnd == nullptr || ::GetWindowThreadProcessId(hwnd, nullptr) == ::GetCurrentThreadId());
  static_cast<void>(hwnd);
}

float clamp_zoom(float value) noexcept {
  if (!std::isfinite(value)) {
    return 1.0f;
  }
  return std::clamp(value, kMinZoom, kMaxZoom);
}

// How far one wheel notch scrolls, in DIP: the number of lines the system asks a notch to be worth
// -- WHEEL_PAGESCROLL when it is worth a page -- or the fixed notch of a system that does not say.
float notch_scroll_dip(float client_dip_height) noexcept {
  UINT lines = 0;
  if (::SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0)) {
    if (lines == WHEEL_PAGESCROLL) {
      return client_dip_height > 0.0f ? client_dip_height : kScrollNotchDip;
    }
    if (lines > 0) {
      return static_cast<float>(lines) * kScrollLineDip;
    }
  }
  return kScrollNotchDip;
}

// A canvas smaller than one pixel still needs a pixel, and the pixel count is what a target
// bitmap has to be.
int canvas_pixels(float dip, float scale) noexcept {
  const int pixels = static_cast<int>(std::lround(dip * scale));
  return pixels > 0 ? pixels : 1;
}

D2D1_BITMAP_PROPERTIES1 pixel_properties(D2D1_BITMAP_OPTIONS options,
                                         D2D1_ALPHA_MODE alpha_mode) noexcept {
  return D2D1::BitmapProperties1(
      options, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, alpha_mode), 96.0f, 96.0f);
}

LRESULT CALLBACK view_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

bool register_window_class() {
  // A second view of the same process finds the class already registered, which is not a
  // failure: the class is the process's, not the view's.
  static const bool registered = [] {
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof window_class;
    // CS_HREDRAW and CS_VREDRAW repaint the whole client on a resize, and CS_DBLCLKS has the
    // system report double clicks, which page selection will need.
    window_class.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    window_class.lpfnWndProc = &view_window_proc;
    window_class.hInstance = ::GetModuleHandleW(nullptr);
    // No class cursor: the host's own cursor shows over the pages until the control starts
    // managing one of its own.
    window_class.hCursor = nullptr;
    // Every pixel comes from the paint handler, which erases with the background colour itself.
    window_class.hbrBackground = nullptr;
    window_class.lpszClassName = kWindowClassName;
    return ::RegisterClassExW(&window_class) != 0 ||
           ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
  }();
  return registered;
}

ViewCore* core_of_window(HWND hwnd) noexcept {
  return reinterpret_cast<ViewCore*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

// The document's bytes, because Package::open_file reports "cannot read the file" and "read
// it, and it is not a package" with the same exception, and the C API reports those two with
// different statuses. The bytes read here are exactly the bytes parsed.
std::vector<std::byte> read_document(const std::wstring& path) {
  const std::filesystem::path file_path(path);
  // The path in the message is UTF-8, like the C API's last error: the ANSI conversion
  // std::filesystem::path::string() does throws for a name outside the host's code page, and a
  // message about a file that could not be read is no place to throw.
  const std::string name = ofd::detail::utf8_path(file_path);
  std::ifstream file(file_path, std::ios::binary);
  if (!file) {
    throw OpenError("the document could not be opened: \"" + name + '"');
  }
  file.seekg(0, std::ios::end);
  const std::streamoff size = file.tellg();
  if (size < 0) {
    throw OpenError("the size of the document could not be determined: \"" + name + '"');
  }
  file.seekg(0, std::ios::beg);

  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  if (size > 0) {
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    if (!file) {
      throw OpenError("the document could not be read: \"" + name + '"');
    }
  }
  return bytes;
}

}  // namespace

bool is_device_lost(HRESULT hr) noexcept {
  return hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED ||
         hr == DXGI_ERROR_DEVICE_RESET;
}

int ViewCore::page_count() const noexcept {
  return package ? static_cast<int>(package->pages().size()) : 0;
}

bool ViewCore::notify(ofd_event_type type, const char* message) noexcept {
  if (event_callback == nullptr) {
    return true;
  }
  ofd_event event{};
  event.type = type;
  event.page_index = current_page;
  event.zoom = zoom;
  event.message = type == OFD_EVENT_ERROR ? message : nullptr;
  try {
    event_callback(event_user, &event);
    return true;
  } catch (...) {
    return false;
  }
}

void ViewCore::set_event_callback(ofd_event_cb callback, void* user) noexcept {
  debug_assert_ui_thread(hwnd);
  event_callback = callback;
  event_user = callback != nullptr ? user : nullptr;
}

void ViewCore::emit(ofd_event_type type, const char* message) noexcept {
  if (notify(type, message)) {
    return;
  }
  // A C++ callback that throws must not reach the C boundary, and the change it was shown is
  // already in effect, so there is nothing to roll back. The throw itself is what the callback
  // hears about next; a throw from that one is dropped, because by then there is nowhere left to
  // report it and the alternative would be to report it forever.
  try {
    last_error = "the event callback threw an exception";
  } catch (...) {
  }
  static_cast<void>(notify(OFD_EVENT_ERROR, last_error.c_str()));
}

void ViewCore::report_error(std::string message) noexcept {
  if (holding_reports) {
    try {
      held_reports.push_back(std::move(message));
    } catch (...) {
      // A report that cannot be held cannot be delivered either; the open it belongs to is
      // already the answer the host got.
    }
    return;
  }
  emit(OFD_EVENT_ERROR, message.c_str());
}

void ViewCore::flush_held_reports() noexcept {
  holding_reports = false;
  // Swapped out before the first callback runs, so a report raised by a re-entrant call is
  // reported as it happens instead of appending to the list being walked.
  std::vector<std::string> held;
  held.swap(held_reports);
  for (const std::string& message : held) {
    emit(OFD_EVENT_ERROR, message.c_str());
  }
}

const ofd::DisplayList* ViewCore::cached_page(int index) const noexcept {
  for (const CachedPage& cached : page_cache) {
    if (cached.index == index) {
      return &cached.list;
    }
  }
  return nullptr;
}

float ViewCore::page_width_dip(int index) const {
  // Whatever the caller asks about -- a callback may have closed the document or opened a
  // smaller one under a layout that is still running -- a page the open document does not have
  // is 0 DIP wide, not a read past the end of it.
  if (!package || index < 0 || index >= page_count()) {
    return 0.0f;
  }
  // The box the page's own content declares beats the one Document.xml does, because it is the box
  // the paint fills: a fit or a page offset measured against the other one disagrees with what the
  // client shows.
  const ofd::DisplayList* const list = cached_page(index);
  if (list != nullptr && list->width_dip > 0.0f) {
    return list->width_dip;
  }
  return ofd::mm_to_dip(package->pages()[static_cast<std::size_t>(index)].width_mm);
}

float ViewCore::page_height_dip(int index) const {
  if (!package || index < 0 || index >= page_count()) {
    return 0.0f;
  }
  const ofd::DisplayList* const list = cached_page(index);
  if (list != nullptr && list->height_dip > 0.0f) {
    return list->height_dip;
  }
  return ofd::mm_to_dip(package->pages()[static_cast<std::size_t>(index)].height_mm);
}

void ViewCore::invalidate() const {
  if (hwnd != nullptr) {
    ::InvalidateRect(hwnd, nullptr, FALSE);
  }
}

float ViewCore::content_height_dip() const noexcept {
  if (!package || page_count() == 0) {
    return 0.0f;
  }
  const auto last = static_cast<std::size_t>(page_count() - 1);
  const float top = last < page_tops_dip.size() ? page_tops_dip[last] : 0.0f;
  return top + page_height_dip(static_cast<int>(last));
}

float ViewCore::max_scroll_dip() const noexcept {
  if (client_height <= 0 || !(zoom > 0.0f)) {
    return 0.0f;
  }
  const float visible_dip =
      static_cast<float>(client_height) / dpi_scale() / zoom;
  const float furthest = content_height_dip() - visible_dip;
  return furthest > 0.0f ? furthest : 0.0f;
}

void ViewCore::scroll_to(float y) {
  const float clamped = std::clamp(y, 0.0f, max_scroll_dip());
  if (clamped == scroll_y_dip) {
    return;
  }
  scroll_y_dip = clamped;
  invalidate();
}

void ViewCore::scroll_by(float dy) { scroll_to(scroll_y_dip + dy); }

void ViewCore::zoom_about(float value, float anchor_client_y_dip) {
  const float clamped = clamp_zoom(value);
  if (clamped == zoom) {
    return;
  }
  // client row = (document row - scroll) * zoom, so keeping the document row under the anchor
  // under it means moving the scroll by what the new zoom took away.
  const float anchor_document_dip = scroll_y_dip + anchor_client_y_dip / zoom;
  zoom = clamped;
  // A zoom the reader made with the wheel is their own decision, like one a host sets: a resize
  // must not undo it.
  fit_mode = FitMode::Manual;
  scroll_to(anchor_document_dip - anchor_client_y_dip / zoom);
  // The scroll may land where it already was -- zooming out at the top of the document clamps to
  // the 0 it was at -- so the new zoom alone is the reason the client has to be painted again.
  invalidate();
  emit(OFD_EVENT_ZOOM_CHANGED);
}

void ViewCore::on_wheel(int delta, int client_y, bool control_down) {
  debug_assert_ui_thread(hwnd);
  if (!package || delta == 0) {
    return;
  }
  const float notches = static_cast<float>(delta) / static_cast<float>(WHEEL_DELTA);
  if (control_down) {
    zoom_about(zoom * std::pow(kZoomPerNotch, notches),
               static_cast<float>(client_y) / dpi_scale());
    return;
  }
  // A delta towards the user is negative and scrolls down the document, which is a later row.
  scroll_by(-notches * notch_scroll_dip(static_cast<float>(client_height) / dpi_scale()));
}

bool ViewCore::on_key(int virtual_key) {
  debug_assert_ui_thread(hwnd);
  if (!package || page_count() == 0) {
    return false;
  }
  switch (virtual_key) {
    case VK_NEXT:
      // The page keys walk the document and stop at its ends, so a key held down at the last page
      // changes nothing instead of failing.
      if (current_page + 1 < page_count()) {
        go_to_page(current_page + 1);
      }
      return true;
    case VK_PRIOR:
      if (current_page > 0) {
        go_to_page(current_page - 1);
      }
      return true;
    case VK_HOME:
      go_to_page(0);
      return true;
    case VK_END:
      go_to_page(page_count() - 1);
      return true;
    case VK_UP:
      scroll_by(-kScrollLineDip);
      return true;
    case VK_DOWN:
      scroll_by(kScrollLineDip);
      return true;
    default:
      return false;
  }
}

ViewCore* ViewCore::create(HWND parent, const ViewOptions& options) {
  if (!register_window_class()) {
    throw std::runtime_error("the control's window class could not be registered");
  }

  auto core = std::make_unique<ViewCore>();
  core->options = options;
  // A control inherits the DPI of the monitor its parent is on; WM_DPICHANGED corrects this
  // as soon as either moves to another one.
  core->dpi = dpi_of(parent);
  core->create_device_objects();

  const HWND hwnd = ::CreateWindowExW(0, kWindowClassName, L"", WS_CHILD | WS_VISIBLE, 0, 0, 0,
                                     0, parent, nullptr, ::GetModuleHandleW(nullptr), core.get());
  if (hwnd == nullptr) {
    throw std::runtime_error("the control window could not be created");
  }
  core->hwnd = hwnd;
  return core.release();
}

void ViewCore::open(const std::wstring& path) {
  debug_assert_ui_thread(hwnd);
  ofd::Package opened = ofd::Package::open_bytes(read_document(path));
  ofd::ResourceSet opened_resources = ofd::load_resources(opened);
  // Neither table survives a document change (see create_render_objects), and the previous
  // document's laid-out pages are stale the moment the package is replaced. Both are rebuilt
  // before the new document is committed, so nothing half-opened is left behind.
  create_render_objects();
  package = std::move(opened);
  resources = std::move(opened_resources);

  current_page = 0;
  scroll_y_dip = 0.0f;
  page_cache.clear();
  // The stamps are laid out once, from the signatures the package carries, so the page that
  // shows a seal does not pay for parsing the seal's own package on every repaint.
  load_seals();
  // Laying the page on show out to measure the fit is what finds a page whose text degraded, and
  // an OFD_EVENT_ERROR that arrived before OFD_EVENT_DOC_OPENED would describe a document the
  // host has not been told about yet. Those reports wait until the open has been announced.
  holding_reports = true;
  try {
    relayout();
  } catch (...) {
    // A layout that threw did not get as far as an open the host hears about, so there is nothing
    // left to hold the reports for.
    holding_reports = false;
    held_reports.clear();
    throw;
  }
  invalidate();
  // The state is the new document's now, which is what the two events describe: there is a
  // document, and it shows its first page.
  emit(OFD_EVENT_DOC_OPENED);
  emit(OFD_EVENT_PAGE_CHANGED);
  flush_held_reports();
}

void ViewCore::close() {
  debug_assert_ui_thread(hwnd);
  package.reset();
  resources = ofd::ResourceSet{};
  page_cache.clear();
  seals.clear();
  seal_packages.clear();
  seal_lists.clear();
  page_tops_dip.clear();
  current_page = 0;
  scroll_y_dip = 0.0f;
  zoom = 1.0f;
  // A control with no document has no page to fit, so it starts over the way it was created: the
  // zoom a host set, and with it the mode that stopped a resize from fitting, do not outlive the
  // document they were set for.
  fit_mode = FitMode::Width;
  create_render_objects();
  invalidate();
}

void ViewCore::go_to_page(int index) {
  debug_assert_ui_thread(hwnd);
  if (!package) {
    throw std::invalid_argument("no document is open");
  }
  if (index < 0 || index >= page_count()) {
    throw std::out_of_range("page index out of range");
  }
  const bool changed = current_page != index;
  current_page = index;
  // Furthest change first: another page is another width, and a fit mode has to follow it. The
  // page's top is only known once the pages before it have been laid out.
  relayout();
  scroll_to(index < static_cast<int>(page_tops_dip.size())
                ? page_tops_dip[static_cast<std::size_t>(index)]
                : 0.0f);
  invalidate();
  // Only another page is a change; showing the one already on show leaves the host's picture of
  // the view right, and a page key held down at an end must not flood the callback.
  if (changed) {
    emit(OFD_EVENT_PAGE_CHANGED);
  }
}

void ViewCore::set_zoom(float value) {
  debug_assert_ui_thread(hwnd);
  const float previous = zoom;
  zoom = clamp_zoom(value);
  // A host that sets the zoom has said what it wants the page to be; a resize must not undo it.
  fit_mode = FitMode::Manual;
  // Zooming out fits more of the page into the client area, which may leave the view scrolled
  // past the new end.
  scroll_to(scroll_y_dip);
  invalidate();
  if (zoom != previous) {
    emit(OFD_EVENT_ZOOM_CHANGED);
  }
}

void ViewCore::fit(ofd_fit_mode mode) {
  debug_assert_ui_thread(hwnd);
  const float previous = zoom;
  switch (mode) {
    case OFD_FIT_WIDTH:
      fit_mode = FitMode::Width;
      relayout();
      break;
    case OFD_FIT_PAGE:
      fit_mode = FitMode::Page;
      relayout();
      break;
    case OFD_FIT_ACTUAL:
      fit_mode = FitMode::Manual;
      zoom = 1.0f;
      break;
    default:
      throw std::invalid_argument("unknown fit mode");
  }
  // The fit the mode just chose shows a different amount of the page, so the old scroll may be
  // past the new end.
  scroll_to(scroll_y_dip);
  invalidate();
  // A fit is the host asking for another zoom, so it is one change whichever way it arrived.
  if (zoom != previous) {
    emit(OFD_EVENT_ZOOM_CHANGED);
  }
}

void ViewCore::relayout() {
  page_tops_dip.clear();
  if (package) {
    const int count = page_count();
    if (count > 0) {
      // The page on show is laid out first, so the fit below is measured against the box that page
      // will paint at. A page the package cannot lay out costs the fallback size, not the layout.
      try {
        static_cast<void>(page_list(std::clamp(current_page, 0, count - 1)));
      } catch (const std::exception&) {
      }
      // Laying that page out is what reports a page whose text fell back to a system font, and
      // that report is the host's callback running: it may close the document, or open another
      // one and have it laid out itself. Nothing captured before the callback describes the view
      // any more once it has, so the document is read again here -- page_height_dip() answers 0
      // for an index the document no longer has, which is what keeps a shorter document to wrong
      // offsets instead of a read past its end -- and the offsets are collected in a vector of
      // their own, because the one the nested layout filled describes that document and not this
      // pass over it.
      if (!package) {
        // A closed document has cleared the offsets, the zoom and the scroll itself.
        return;
      }
      std::vector<float> tops;
      tops.reserve(package->pages().size());
      float top = 0.0f;
      for (int index = 0; index < page_count(); ++index) {
        tops.push_back(top);
        top += page_height_dip(index) + options.page_gap_dip;
      }
      page_tops_dip = std::move(tops);
    }
  }
  apply_fit();
  // A smaller client area, or a zoom that fits more of the page into one, can leave the view
  // scrolled past the end of the document.
  scroll_to(scroll_y_dip);
}

void ViewCore::apply_fit() {
  if (!package || page_count() == 0 || fit_mode == FitMode::Manual) {
    return;
  }
  if (client_width <= 0 || client_height <= 0) {
    return;
  }

  const int index = std::clamp(current_page, 0, page_count() - 1);
  const float width_dip = page_width_dip(index);
  if (!(width_dip > 0.0f)) {
    return;
  }
  // The fit is measured against the client area in DIP, so the zoom it produces is the same at
  // every DPI and the page still fills the window after a monitor change.
  const float client_dip_width = static_cast<float>(client_width) / dpi_scale();
  float value = client_dip_width / width_dip;
  const float height_dip = page_height_dip(index);
  if (fit_mode == FitMode::Page && height_dip > 0.0f) {
    const float client_dip_height = static_cast<float>(client_height) / dpi_scale();
    value = std::min(value, client_dip_height / height_dip);
  }
  zoom = clamp_zoom(value);
}

// The document's stamps, laid out once: a seal is a small OFD package of its own, embedded in
// the signature's SignedValue, so each one is opened, parsed and laid out the way a page is.
// A seal that cannot be read -- no embedded package, a package that is not an OFD, a page
// whose content will not parse -- costs its own stamp and nothing else.
void ViewCore::load_seals() {
  seals.clear();
  seal_packages.clear();
  seal_lists.clear();
  if (!package) {
    return;
  }
  seals = ofd::read_seals(*package);
  seal_packages.resize(seals.size());
  seal_lists.resize(seals.size());
  for (std::size_t index = 0; index < seals.size(); ++index) {
    if (seals[index].package.empty()) {
      continue;
    }
    try {
      ofd::Package stamp = ofd::Package::open_bytes(std::move(seals[index].package));
      seals[index].package.clear();
      if (stamp.pages().empty()) {
        continue;
      }
      const ofd::ResourceSet stamp_resources = ofd::load_resources(stamp);
      const ofd::PageContent stamp_content =
          ofd::parse_content(stamp.page_content_xml(0), stamp_resources);
      ofd::Package* const source = &stamp;
      ofd::LayoutInput seal_input;
      seal_input.content = &stamp_content;
      seal_input.page = &stamp.pages()[0];
      seal_input.res = &stamp_resources;
      seal_input.fetch_entry = [source](std::string_view entry) {
        return source->read_entry_cached(entry);
      };
      seal_lists[index] = ofd::layout_page(seal_input);
      // The package must outlive the layout's node references, so it moves in only after the
      // list has been built from it.
      seal_packages[index] = std::move(stamp);
    } catch (...) {
      seal_lists[index] = ofd::DisplayList{};
    }
  }
}

// Puts the stamps that belong to page `index` on top of its list, each scaled to the Boundary
// its signature declares. A seal whose package is its own page box scales by whichever of the
// two axes is tighter, so a stamp is never stretched.
void ViewCore::append_seals(ofd::DisplayList& list, int index) const {
  if (!package || index < 0 || static_cast<std::size_t>(index) >= package->pages().size()) {
    return;
  }
  const std::string& page_id = package->pages()[static_cast<std::size_t>(index)].id;
  for (std::size_t stamp = 0; stamp < seals.size(); ++stamp) {
    const ofd::SealStamp& seal = seals[stamp];
    const ofd::DisplayList& seal_list = seal_lists[stamp];
    if (seal.page_id != page_id || seal_list.items.empty()) {
      continue;
    }
    if (!(seal_list.width_dip > 0.0f) || !(seal_list.height_dip > 0.0f)) {
      continue;
    }
    const float width_dip = seal.boundary.w * ofd::kDipPerMm;
    const float height_dip = seal.boundary.h * ofd::kDipPerMm;
    const float scale =
        std::min(width_dip / seal_list.width_dip, height_dip / seal_list.height_dip);
    if (!std::isfinite(scale) || !(scale > 0.0f)) {
      continue;
    }
    ofd::append_transformed(list, seal_list, scale, seal.boundary.x * ofd::kDipPerMm,
                            seal.boundary.y * ofd::kDipPerMm);
  }
}

const ofd::DisplayList& ViewCore::lay_out_page(int index) {
  if (!package) {
    throw std::logic_error("no document is open");
  }
  if (index < 0 || index >= page_count()) {
    throw std::out_of_range("page index out of range");
  }

  // The page's content and the resources it names, laid out once. layout_page degrades an item
  // it cannot resolve instead of failing, so the only throw here is a page the package cannot
  // read at all.
  const std::vector<ofd::PageInfo>& pages = package->pages();
  const auto page0 = static_cast<std::size_t>(index);
  const ofd::PageContent content =
      ofd::parse_content(package->page_content_xml(page0), resources);

  // The page's Background templates paint before its own content. Every background
  // reference the page makes contributes its layers, in document order, to one content; the
  // template's own page box is unused, because the page's own box is the canvas. A template
  // the package names but does not ship costs that template and nothing else.
  ofd::PageContent background_template;
  for (const ofd::TemplateRef& reference : content.templates) {
    if (!reference.background) {
      continue;
    }
    pugi::xml_node template_root;
    try {
      template_root = package->template_page_xml(reference.id);
    } catch (const ofd::PackageError&) {
      continue;
    }
    if (!template_root) {
      continue;
    }
    ofd::PageContent template_content = ofd::parse_content(template_root, resources);
    for (ofd::Layer& layer : template_content.layers) {
      background_template.layers.push_back(std::move(layer));
    }
  }

  ofd::Package* const document = &*package;
  ofd::LayoutInput input;
  input.content = &content;
  input.background_template =
      background_template.layers.empty() ? nullptr : &background_template;
  input.page = &pages[page0];
  input.res = &resources;
  input.fetch_entry = [document](std::string_view entry) {
    // Through the package's cache: a page is laid out again every time it comes back on show,
    // and its images and fonts must not be inflated out of the archive again for it.
    return document->read_entry_cached(entry);
  };

  if (page_cache.size() >= kPageCacheLimit) {
    page_cache.erase(page_cache.begin());
  }
  ofd::DisplayList laid_out = ofd::layout_page(input);
  append_seals(laid_out, index);
  page_cache.push_back(CachedPage{index, std::move(laid_out)});
  return page_cache.back().list;
}

const ofd::DisplayList& ViewCore::page_list(int index) {
  if (const ofd::DisplayList* const cached = cached_page(index)) {
    return *cached;
  }
  const ofd::DisplayList& laid_out = lay_out_page(index);
  // Text that fell back to another font is not the document as written, and the count the display
  // list carries is the one for this page: the font provider only keeps a running total for the
  // whole document, which says nothing about where the fallback is.
  const int degraded = laid_out.degraded_font_count;
  if (degraded == 0) {
    return laid_out;
  }
  const std::string reason = "page " + std::to_string(index + 1) + ": " +
                             std::to_string(degraded) +
                             " text run(s) fell back to a system font";
  report_error(reason);
  // The host's callback may have re-entered the control -- jumped pages, resized it -- and every
  // layout goes into a three-page cache, so the page just laid out may be gone and the reference
  // to it stale. The page asked for is what comes back, laid out again if the re-entrant call
  // evicted it; that second layout reports nothing, so a callback that re-enters on every error
  // cannot recurse forever.
  if (const ofd::DisplayList* const still = cached_page(index)) {
    return *still;
  }
  return lay_out_page(index);
}

void ViewCore::create_device_objects() {
  release_device_objects();
  auto created = std::make_unique<render::D2dDevice>(render::D2dDevice::create());
  // The control scales DPI itself -- every paint hands the renderer `zoom * dpi / 96` -- so the
  // context works in pixels and one DIP is one pixel on the targets made from it.
  created->context()->SetDpi(static_cast<float>(kBaseDpi), static_cast<float>(kBaseDpi));
  device = std::move(created);
  create_render_objects();
}

void ViewCore::create_render_objects() {
  // Reverse order of construction: the renderer borrows the two below it.
  renderer.reset();
  images.reset();
  fonts.reset();
  if (!device) {
    return;
  }
  fonts = std::make_unique<render::FontProvider>(*device);
  images = std::make_unique<render::ImageCache>(*device);
  renderer = std::make_unique<render::D2dRenderer>(*device, fonts.get(), images.get());
}

void ViewCore::release_device_objects() noexcept {
  renderer.reset();
  images.reset();
  fonts.reset();
  device.reset();
}

void ViewCore::release_swap_chain() noexcept {
  swap_chain.Reset();
  buffer_width = 0;
  buffer_height = 0;
}

void ViewCore::on_window_destroyed() noexcept {
  hwnd = nullptr;
  // The swap chain presents to the window and the device objects were made for painting it;
  // neither may outlive it. The core outlives both, so the first thing that has to stop
  // happening is the paint path reaching for a window that is gone.
  release_swap_chain();
  release_device_objects();
}

void ViewCore::create_swap_chain(int width, int height) {
  if (!device) {
    throw std::runtime_error("the control has no device to paint with");
  }
  if (width <= 0 || height <= 0) {
    throw std::runtime_error("the control's client area is empty");
  }

  // The factory behind the device's adapter: CreateSwapChainForHwnd is an IDXGIFactory2 call,
  // and the swap chain has to be made from this DXGI device, or no target built from its back
  // buffer would share the resource domain of the image cache.
  ComPtr<IDXGIAdapter> adapter;
  check(device->dxgi_device()->GetAdapter(adapter.GetAddressOf()), "IDXGIDevice::GetAdapter");
  ComPtr<IDXGIFactory2> factory;
  check(adapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf())),
        "IDXGIAdapter::GetParent(IDXGIFactory2)");

  DXGI_SWAP_CHAIN_DESC1 description{};
  description.Width = static_cast<UINT>(width);
  description.Height = static_cast<UINT>(height);
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.Stereo = FALSE;
  description.SampleDesc.Count = 1;
  description.SampleDesc.Quality = 0;
  description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  description.BufferCount = 2;
  description.Scaling = DXGI_SCALING_STRETCH;
  // A flip model, and no alpha with the desktop: the Direct2D target built from the back
  // buffer is then a plain B8G8R8A8 surface, the same one the cached image bitmaps live in.
  description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
  description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  description.Flags = 0;

  ComPtr<IDXGISwapChain1> created;
  check(factory->CreateSwapChainForHwnd(device->d3d_device(), hwnd, &description, nullptr,
                                       nullptr, created.GetAddressOf()),
        "IDXGIFactory2::CreateSwapChainForHwnd");
  swap_chain = std::move(created);
  buffer_width = width;
  buffer_height = height;
}

HRESULT ViewCore::resize_swap_chain(int width, int height) noexcept {
  if (!swap_chain || width <= 0 || height <= 0) {
    return S_OK;
  }
  if (width == buffer_width && height == buffer_height) {
    return S_OK;
  }
  // A flip-model chain allows nothing to hold the back buffer across this call; the frame's
  // target is released before Present(), so there is never one outstanding here.
  const HRESULT hr = swap_chain->ResizeBuffers(0, static_cast<UINT>(width),
                                               static_cast<UINT>(height),
                                               DXGI_FORMAT_UNKNOWN, 0);
  if (SUCCEEDED(hr)) {
    buffer_width = width;
    buffer_height = height;
  }
  return hr;
}

void ViewCore::apply_client_size(int width, int height) {
  client_width = width > 0 ? width : 0;
  client_height = height > 0 ? height : 0;

  if (swap_chain != nullptr) {
    const HRESULT hr = resize_swap_chain(client_width, client_height);
    // A lost device is left to the next paint, which rebuilds it; anything else is worth
    // reporting, because the window will show the old size until it is fixed.
    if (FAILED(hr) && !is_device_lost(hr) && last_error.empty()) {
      last_error = hresult_text("resizing the swap chain", hr);
    }
  }
  relayout();
  invalidate();
}

void ViewCore::on_size(int width, int height) { apply_client_size(width, height); }

void ViewCore::on_dpi_changed(UINT new_dpi, int width, int height) {
  dpi = new_dpi != 0 ? new_dpi : kBaseDpi;
  // The buffers are client-sized pixels, so a DPI change only matters through the zoom and the
  // page offsets; WM_SIZE has already resized them, and this re-lays out at the new scale.
  apply_client_size(width, height);
}

void ViewCore::on_paint() {
  HRESULT hr = paint_frame();
  // A device reset ends the frame with D2DERR_RECREATE_TARGET, or takes the whole device with
  // it. Everything device-bound -- the font provider and the image cache included, their
  // bitmaps belong to the old device -- is rebuilt, and the frame is painted once more.
  if (is_device_lost(hr) && recreate_device()) {
    hr = paint_frame();
  }
  if (!FAILED(hr)) {
    paint_retry_pending = false;
    return;
  }
  if (last_error.empty()) {
    last_error = hresult_text("painting the control", hr);
  }
  // A frame that failed is a failure the host has no status to see: nothing was called that could
  // return one.
  emit(OFD_EVENT_ERROR, last_error.c_str());
  // The region this frame was for is already validated -- BeginPaint did that before the
  // pointer ever reached here -- so a failed frame would show as a blank client until
  // something else invalidated it. Anything but device loss (which just repainted above) asks
  // for one more frame, and one only: a failure that never clears must not spin the message
  // loop. The request is a flag rather than an InvalidateRect here, because EndPaint
  // validates the region again on the way out; the window procedure honours the flag after it.
  if (!is_device_lost(hr) && !paint_retry_pending) {
    paint_retry_pending = true;
    paint_retry_requested = true;
  }
}

bool ViewCore::recreate_device() {
  // The swap chain was made from the device that just left; it cannot outlive it.
  release_swap_chain();
  try {
    create_device_objects();
  } catch (const std::exception& error) {
    last_error = std::string("the graphics device could not be recreated: ") + error.what();
    return false;
  } catch (...) {
    last_error = "the graphics device could not be recreated";
    return false;
  }
  return true;
}

HRESULT ViewCore::paint_frame() {
  if (hwnd == nullptr || client_width <= 0 || client_height <= 0) {
    return S_OK;
  }
  if (inject_paint_failure != S_OK) {
    const HRESULT injected = inject_paint_failure;
    inject_paint_failure = S_OK;
    return injected;
  }
  if (!device) {
    try {
      create_device_objects();
    } catch (const std::exception& error) {
      last_error = std::string("the graphics device could not be created: ") + error.what();
      return E_FAIL;
    }
  }

  if (!swap_chain) {
    try {
      create_swap_chain(client_width, client_height);
    } catch (const std::exception& error) {
      last_error = error.what();
      return E_FAIL;
    }
  } else {
    const HRESULT resized = resize_swap_chain(client_width, client_height);
    if (FAILED(resized)) {
      return resized;
    }
  }

  ID2D1DeviceContext* const context = device->context();
  // One frame: take the current back buffer, bind it as the target, draw, and let both go again
  // before Present(). A flip-model chain must not be presenting while anything still holds the
  // buffer, which is why the target is a local and not a member kept between frames.
  ComPtr<IDXGISurface> surface;
  HRESULT hr = swap_chain->GetBuffer(0, IID_PPV_ARGS(surface.GetAddressOf()));
  if (FAILED(hr)) {
    return hr;
  }
  ComPtr<ID2D1Bitmap1> target;
  const D2D1_BITMAP_PROPERTIES1 properties =
      pixel_properties(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                       D2D1_ALPHA_MODE_IGNORE);
  hr = context->CreateBitmapFromDxgiSurface(surface.Get(), &properties, target.GetAddressOf());
  if (FAILED(hr)) {
    return hr;
  }

  context->SetTarget(target.Get());
  hr = paint_pages();
  context->SetTarget(nullptr);
  target.Reset();
  surface.Reset();
  if (FAILED(hr)) {
    return hr;
  }
  return swap_chain->Present(1, 0);
}

HRESULT ViewCore::paint_pages() {
  ID2D1DeviceContext* const context = device->context();
  context->BeginDraw();
  context->Clear(color_from_argb(options.background_argb));

  HRESULT result = S_OK;
  bool page_failed = false;
  try {
    const float scale = zoom * dpi_scale();
    // Only the pages the client area shows are laid out: a document with a thousand pages must
    // not cost a thousand layouts to paint one. The client shows in document DIP what it has in
    // pixels divided by the scale the pages are painted at -- a zoomed-out page puts more of the
    // document on screen than the client has rows, so the band cannot be measured in client DIP.
    const float view_top = scroll_y_dip;
    const float view_bottom = view_top + static_cast<float>(client_height) / scale;
    if (renderer != nullptr) {
      for (int index = 0; index < page_count(); ++index) {
        const float top = index < static_cast<int>(page_tops_dip.size())
                              ? page_tops_dip[static_cast<std::size_t>(index)]
                              : 0.0f;
        if (top + page_height_dip(index) <= view_top || top >= view_bottom) {
          continue;
        }

        const ofd::DisplayList* list = nullptr;
        try {
          list = &page_list(index);
        } catch (const std::exception& error) {
          // One page the package cannot read must not cost the pages around it.
          last_error = "page " + std::to_string(index + 1) + ": " + error.what();
          page_failed = true;
          continue;
        }
        // The page's place in the document travels as the target's transform; the renderer
        // composes it with its own DIP-to-pixel scale, so the page is drawn scaled at that
        // offset.
        context->SetTransform(D2D1::Matrix3x2F::Translation(0.0f, top - view_top));
        renderer->draw(*list, context, scale);
      }
      context->SetTransform(D2D1::Matrix3x2F::Identity());
    }
  } catch (const std::exception& error) {
    // The renderer leaves a target it failed on half drawn, so the frame ends here. EndDraw
    // below reports the device behind it, which is what the caller checks for.
    last_error = error.what();
    result = E_FAIL;
  }

  const HRESULT ended = context->EndDraw();
  if (page_failed) {
    // Reported once the draw session is closed, so the callback cannot be handed a frame that is
    // half drawn.
    emit(OFD_EVENT_ERROR, last_error.c_str());
  }
  return FAILED(ended) ? ended : result;
}

bool render_page_to_bitmap(ViewCore& view, int page, float zoom, int* w, int* h, int* stride,
                           std::vector<std::uint8_t>* out, std::uint32_t background_argb) {
  if (w == nullptr || h == nullptr || stride == nullptr || out == nullptr) {
    return false;
  }
  debug_assert_ui_thread(view.hwnd);
  *w = 0;
  *h = 0;
  *stride = 0;
  out->clear();
  if (view.device == nullptr || view.renderer == nullptr || !view.package) {
    return false;
  }
  if (page < 0 || page >= view.page_count() || !(zoom > 0.0f) || !std::isfinite(zoom)) {
    return false;
  }

  ID2D1DeviceContext* const context = view.device->context();
  // Puts the context back the way it was found, so a helper the tests call between paints
  // leaves nothing behind -- target, transform and draw session alike.
  struct Restore {
    explicit Restore(ID2D1DeviceContext* context) : target_context(context) {
      target_context->GetTarget(previous_target.GetAddressOf());
      target_context->GetTransform(&previous_transform);
    }
    ID2D1DeviceContext* target_context;
    ComPtr<ID2D1Image> previous_target;
    D2D1_MATRIX_3X2_F previous_transform{};
    bool draw_open{false};
    ~Restore() {
      if (draw_open) {
        static_cast<void>(target_context->EndDraw());
      }
      target_context->SetTransform(previous_transform);
      target_context->SetTarget(previous_target.Get());
    }
  } restore(context);

  try {
    const ofd::DisplayList& list = view.page_list(page);
    const float scale = zoom * view.dpi_scale();
    const int width = canvas_pixels(list.width_dip, scale);
    const int height = canvas_pixels(list.height_dip, scale);
    const D2D1_SIZE_U size = D2D1::SizeU(static_cast<UINT32>(width),
                                        static_cast<UINT32>(height));

    ComPtr<ID2D1Bitmap1> target;
    check(context->CreateBitmap(size, nullptr, 0,
                               pixel_properties(D2D1_BITMAP_OPTIONS_TARGET,
                                                D2D1_ALPHA_MODE_PREMULTIPLIED),
                               target.GetAddressOf()),
          "ID2D1DeviceContext::CreateBitmap(target)");

    context->SetTarget(target.Get());

    context->BeginDraw();
    restore.draw_open = true;
    context->Clear(color_from_argb(background_argb));
    view.renderer->draw(list, context, scale);
    const HRESULT ended = context->EndDraw();
    restore.draw_open = false;
    check(ended, "ID2D1DeviceContext::EndDraw");

    // Reading a target back needs a copy into a bitmap the CPU may map.
    ComPtr<ID2D1Bitmap1> staging;
    check(context->CreateBitmap(size, nullptr, 0,
                               pixel_properties(D2D1_BITMAP_OPTIONS_CPU_READ |
                                                    D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                D2D1_ALPHA_MODE_PREMULTIPLIED),
                               staging.GetAddressOf()),
          "ID2D1DeviceContext::CreateBitmap(staging)");
    check(staging->CopyFromBitmap(nullptr, target.Get(), nullptr),
          "ID2D1Bitmap::CopyFromBitmap");

    D2D1_MAPPED_RECT mapped{};
    check(staging->Map(D2D1_MAP_OPTIONS_READ, &mapped), "ID2D1Bitmap::Map");
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 4;
    if (mapped.pitch < row_bytes) {
      static_cast<void>(staging->Unmap());
      throw std::runtime_error("the mapped bitmap has a stride smaller than its width");
    }
    out->resize(row_bytes * static_cast<std::size_t>(height));
    for (int row = 0; row < height; ++row) {
      std::memcpy(out->data() + static_cast<std::size_t>(row) * row_bytes,
                  mapped.bits + static_cast<std::size_t>(row) * mapped.pitch, row_bytes);
    }
    check(staging->Unmap(), "ID2D1Bitmap::Unmap");

    *w = width;
    *h = height;
    *stride = static_cast<int>(row_bytes);
    return true;
  } catch (const std::exception&) {
    out->clear();
    *w = 0;
    *h = 0;
    *stride = 0;
    return false;
  }
}

namespace {

LRESULT CALLBACK view_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_NCCREATE) {
    const auto* const create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
  }
  ViewCore* const core = core_of_window(hwnd);

  // Nothing may cross back into user32: an exception unwinding into the message loop has no
  // handler on the other side of it. The message is lost, so the failure is only recorded.
  try {
    switch (message) {
      case WM_NCCREATE:
        // A control window without a core is not a control: refuse it rather than create one
        // whose messages have nowhere to go.
        return core != nullptr ? TRUE : FALSE;
      case WM_PAINT: {
        PAINTSTRUCT paint{};
        ::BeginPaint(hwnd, &paint);
        if (core != nullptr) {
          core->on_paint();
        }
        ::EndPaint(hwnd, &paint);
        // EndPaint validates the region the frame was handed, and with it any invalidation the
        // frame itself made, so a failed frame can only be asked for again from here.
        if (core != nullptr && core->paint_retry_requested) {
          core->paint_retry_requested = false;
          ::InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
      }
      case WM_ERASEBKGND:
        // The paint handler clears the whole client; letting Windows erase first would only
        // flicker.
        return 1;
      case WM_MOUSEWHEEL:
        if (core != nullptr) {
          // A wheel message carries the pointer in screen coordinates; the zoom is anchored to a
          // client row, so the pointer has to be converted first.
          POINT pointer{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))};
          ::ScreenToClient(hwnd, &pointer);
          core->on_wheel(GET_WHEEL_DELTA_WPARAM(wparam), pointer.y,
                         (GET_KEYSTATE_WPARAM(wparam) & MK_CONTROL) != 0);
        }
        return 0;
      case WM_KEYDOWN:
        // A key the control does not answer is left to the system, so a host that gave it the
        // focus keeps its own keyboard handling.
        if (core != nullptr && core->on_key(static_cast<int>(wparam))) {
          return 0;
        }
        break;
      case WM_LBUTTONDOWN:
        // A click is how the control gets the focus, and with it the page keys.
        ::SetFocus(hwnd);
        return 0;
      case WM_SIZE:
        if (core != nullptr) {
          core->on_size(LOWORD(lparam), HIWORD(lparam));
        }
        return 0;
      case WM_DPICHANGED:
        // A host forwards this message to the control when it wants the new DPI to arrive at
        // once. Its lparam is the rectangle the system suggests for the window the message was
        // meant for -- the host's own frame -- so a control that moved itself onto it would jump
        // out of the layout its host gave it. Only the DPI is taken here; the system tells the
        // child about the change itself through WM_DPICHANGED_AFTERPARENT.
        if (core != nullptr) {
          RECT client{};
          ::GetClientRect(hwnd, &client);
          core->on_dpi_changed(HIWORD(wparam), client.right, client.bottom);
        }
        return 0;
      case WM_DPICHANGED_AFTERPARENT:
        // Sent to every child whose parent moved to a monitor of another DPI, so the control
        // picks the new scale up without the host forwarding anything. The message carries no
        // DPI of its own: the window's is asked for.
        if (core != nullptr) {
          RECT client{};
          ::GetClientRect(hwnd, &client);
          core->on_dpi_changed(dpi_of(hwnd), client.right, client.bottom);
        }
        return 0;
      case WM_DESTROY:
        // The swap chain presents to this window and must not outlive it.
        if (core != nullptr) {
          core->release_swap_chain();
        }
        return 0;
      case WM_NCDESTROY:
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        // The core is not deleted here: the host may have destroyed this window by
        // destroying its own, without ever calling ofd_view_destroy, and the handle it holds
        // must still be readable afterwards. ofd_view_destroy owns the delete.
        if (core != nullptr) {
          core->on_window_destroyed();
        }
        return 0;
      default:
        break;
    }
  } catch (...) {
    if (core != nullptr) {
      try {
        core->last_error = "an exception escaped the control's window procedure";
      } catch (...) {
      }
    }
    return 0;
  }
  return ::DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace

}  // namespace ofd::ui
