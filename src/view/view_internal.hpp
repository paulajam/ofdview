#pragma once

// The control's own model: one ViewCore per window, reached through the window's
// GWLP_USERDATA and handed out as the opaque ofd_view the C API exposes.
//
// The window class, the message handling and the painting live in view.cpp; the C API in
// src/api/ofdview_api.cpp is only the exception-free surface over this. Tests reach in here
// as well, because the parts that cannot be provoked from outside -- a device reset, a DPI
// change without a monitor that has one -- are the parts worth pinning.

// The control measures in pixels and does its own DPI scaling (zoom times DPI over 96), so
// windows.h's min/max macros must not shadow std::min/std::max in the sources that include
// this header. The public header is included after them for the same reason.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <d2d1_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include "ofd/display_list.hpp"
#include "ofd/package.hpp"
#include "ofd/resources.hpp"
#include "ofd/signature.hpp"
#include "ofdview/ofdview.h"
#include "render/d2d_device.hpp"
#include "render/d2d_renderer.hpp"
#include "render/font_provider.hpp"
#include "render/image_cache.hpp"

namespace ofd::ui {

// The zoom the control works in. ofd_view_set_zoom() clamps to this pair, and the export keeps to
// it too: one range, because a bitmap at a zoom the control cannot show is not a page it renders.
constexpr float kMinZoom = 0.1f;
constexpr float kMaxZoom = 8.0f;

// The file behind a document could not be read at all -- absent, not a file, unreadable,
// truncated on the way in. Kept apart from the OFD layer's own errors, which mean the bytes
// were read and are not a package: the C API reports the two with different statuses.
struct OpenError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// The three ways a disappearing device reaches the control: Direct2D says the target has to be
// recreated, DXGI says the device was removed or reset. All three are answered the same way --
// every device-bound object is thrown away and rebuilt -- because the font provider and the
// image cache belong to the device that made them.
bool is_device_lost(HRESULT hr) noexcept;

// How the control was configured, without the C API's struct_size compatibility field.
struct ViewOptions {
  std::uint32_t background_argb{0xFFFFFFFFu};
  float page_gap_dip{12.0f};
};

// One laid-out page, kept so a repaint does not lay out again.
struct CachedPage {
  int index{-1};
  ofd::DisplayList list;
};

struct ViewCore {
  // What WM_SIZE leaves the zoom at: Manual means the host set the zoom itself and a resize
  // must not change it.
  enum class FitMode { Manual, Width, Page };

  HWND hwnd{nullptr};
  ViewOptions options;
  // The open document. Optional because Package is move-only with no empty state, and "no
  // document" is what a control that was created but not opened holds.
  std::optional<ofd::Package> package;
  ofd::ResourceSet resources;

  int current_page{0};
  float zoom{1.0f};
  // The document row, in DIP, that the top of the client area shows. The paint loop reads it and
  // the wheel and the keys move it.
  float scroll_y_dip{0.0f};
  FitMode fit_mode{FitMode::Width};
  UINT dpi{96};
  int client_width{0};
  int client_height{0};
  // Top of each page in DIP, from the sizes Document.xml declares for them, so the paint loop
  // can place a page without laying out every page before it.
  std::vector<float> page_tops_dip;

  // Everything device-bound. Declared device first, so the caches built on it are destroyed
  // before the device they belong to: an image bitmap outliving its device is a leak of
  // device memory, not a crash, but it is still wrong.
  std::unique_ptr<render::D2dDevice> device;
  std::unique_ptr<render::FontProvider> fonts;
  std::unique_ptr<render::ImageCache> images;
  std::unique_ptr<render::D2dRenderer> renderer;
  // The swap chain's buffers are client-sized pixels; a flip-model chain forbids anything
  // holding a back-buffer reference across Present(), so the target is made per frame and is
  // not kept here.
  Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain;
  int buffer_width{0};
  int buffer_height{0};

  std::string last_error;
  // The host's callback, and the pointer it asked to be given back with every event.
  ofd_event_cb event_callback{nullptr};
  void* event_user{nullptr};
  // The failure reports an open in progress has raised, held in the order they arrived until the
  // host has been told the document opened: a report that arrives before OFD_EVENT_DOC_OPENED
  // describes a document the host has not heard of yet. `holding_reports` says whether they are
  // being held; the two are only non-empty and true while open() is laying the document out.
  std::vector<std::string> held_reports;
  bool holding_reports{false};
  // The three most recently laid-out pages, newest last.
  std::vector<CachedPage> page_cache;

  // The document's electronic seals: each signature's StampAnnot, and the little OFD package
  // the seal is stored as, laid out once when the document opens. `seal_packages` keeps those
  // packages alive for as long as their layout may be appended, one slot per seal. A seal that
  // cannot be read is left empty and simply does not draw.
  std::vector<ofd::SealStamp> seals;
  std::vector<std::optional<ofd::Package>> seal_packages;
  std::vector<ofd::DisplayList> seal_lists;

  // Test seam: the next on_paint() reports this result before it paints anything, so a frame
  // that fails -- a real device reset ends one with D2DERR_RECREATE_TARGET, a swap chain that
  // cannot be made ends one with E_FAIL -- can be provoked. Cleared as it is read. The
  // recovery and the retry it drives are the real ones.
  HRESULT inject_paint_failure{S_OK};
  // A frame that failed for a reason other than device loss has asked for one more frame.
  // `paint_retry_requested` is that request, which the window procedure fulfils after EndPaint
  // (the only point where an invalidation survives); `paint_retry_pending` says a failure
  // episode is still in progress, so a failure that never clears cannot spin the message loop.
  bool paint_retry_requested{false};
  bool paint_retry_pending{false};

  // Makes a control as a child of `parent`, with its device and the window around it. Throws
  // std::runtime_error when Windows or Direct3D refuses. The returned core is the caller's to
  // delete exactly once, after its window is gone; the window does not delete it, because a
  // host may destroy the control's window by destroying its own.
  static ViewCore* create(HWND parent, const ViewOptions& options);

  ViewCore() = default;
  ViewCore(const ViewCore&) = delete;
  ViewCore& operator=(const ViewCore&) = delete;
  ~ViewCore() = default;

  int page_count() const noexcept;
  float dpi_scale() const noexcept { return static_cast<float>(dpi) / 96.0f; }
  // The pixels per inch a page rendered at `zoom_factor` is rasterised at: the control's DPI the
  // page is scaled by, times the zoom, so `width / dpi * 25.4` is the page's width in millimetres
  // whatever display the export was made on. Never below one, so a caller has a value to divide
  // by. What the export reports as ofd_bitmap::dpi, and what the PNG writer puts into the file.
  std::uint32_t raster_dpi(float zoom_factor) const noexcept {
    const float scaled = static_cast<float>(dpi) * zoom_factor;
    const auto rounded = static_cast<std::uint32_t>(std::lround(scaled));
    return rounded > 0 ? rounded : 1u;
  }

  // Opens `path` as the document. Throws OpenError when the file cannot be read at all, and
  // the OFD layer's PackageError or ContentError when it was read and is not a valid package.
  void open(const std::wstring& path);
  void close();
  void go_to_page(int index);
  void set_zoom(float value);
  void fit(ofd_fit_mode mode);

  // Hands `type` to the registered callback, with the state the change has already left behind.
  // `message` is the UTF-8 reason an OFD_EVENT_ERROR carries, which is where a failure with no
  // status to return it from is reported; it has to outlive the call. Never throws: a C++
  // callback that does must not reach the C boundary.
  void emit(ofd_event_type type, const char* message = nullptr) noexcept;

  // Registers the host's callback, or removes it when `callback` is null. It stays registered
  // across documents until it is replaced.
  void set_event_callback(ofd_event_cb callback, void* user) noexcept;

  // Repaints the client area into the swap chain. A lost device is rebuilt and the frame
  // painted again once; any other failure is recorded in last_error rather than thrown, because
  // this runs inside WM_PAINT, and asks for one more frame -- the client of a failed frame is
  // stale, and BeginPaint has already validated it.
  void on_paint();
  void on_size(int width, int height);
  // `new_dpi` is what WM_DPICHANGED carried; the client size is the one the control now has.
  void on_dpi_changed(UINT new_dpi, int width, int height);

  // Moves the view. `scroll_y_dip` is the document row the client area starts at, so a larger
  // value shows a later part of the same page, and it is clamped to what the document has.
  void scroll_to(float y);
  void scroll_by(float dy);

  // One WM_MOUSEWHEEL: `delta` is its wheel delta and `client_y` the pointer's row in client
  // pixels -- turning the message's screen coordinates into that is the window's job. With
  // `control_down` the wheel zooms about the pointer instead of scrolling.
  void on_wheel(int delta, int client_y, bool control_down);

  // One WM_KEYDOWN. Returns whether the control used the key, so a key it does not answer is
  // left to the host and to the system.
  bool on_key(int virtual_key);

  // Recomputes the page tops and, while a fit mode is on, the zoom.
  void relayout();

  // One page laid out, from the cache when it is there. The reference is valid until the next
  // call. Throws PackageError when the page cannot be read.
  const ofd::DisplayList& page_list(int index);

  // Releases the swap chain, which the window does before it dies: a flip-model chain must not
  // outlive the window it presents to.
  void release_swap_chain() noexcept;

  // Called from WM_NCDESTROY, whichever way the window is going: `hwnd` becomes null and
  // everything bound to the window is released. The core itself survives -- the API's handle
  // points at it, and the host may still call the accessors -- and is deleted by
  // ofd_view_destroy.
  void on_window_destroyed() noexcept;

 private:
  // One call through the callback, as the event `type` carrying `message`. Returns false when the
  // callback threw; the exception is the caller's to turn into a report.
  bool notify(ofd_event_type type, const char* message) noexcept;

  // Reports a failure the host has to hear about: OFD_EVENT_ERROR now, or held in `held_reports`
  // while a document is being opened, for open() to flush once it has announced the document.
  void report_error(std::string message) noexcept;
  // Stops holding reports and hands the ones that were held to the callback, oldest first.
  void flush_held_reports() noexcept;

  // The document's height in DIP: the top of the last page plus that page, both measured the way
  // the pages are painted.
  float content_height_dip() const noexcept;
  // The furthest `scroll_y_dip` may go. The client area shows `client height / zoom` DIP of the
  // document, so a zoomed-in view scrolls further down the same document.
  float max_scroll_dip() const noexcept;
  // Zooms to `value` about `anchor_client_y_dip`: the document row under that row of the client
  // area stays where it is.
  void zoom_about(float value, float anchor_client_y_dip);

  void apply_client_size(int width, int height);
  void apply_fit();
  // The laid-out page `index`, or null when it is not in the cache.
  const ofd::DisplayList* cached_page(int index) const noexcept;
  // Lays `index` out and puts it in the cache, newest last, without reporting anything about it.
  // The reference is valid until the next page is laid out. Throws PackageError when the page
  // cannot be read.
  const ofd::DisplayList& lay_out_page(int index);

  // Reads and lays out the document's seals, and appends those belonging to page `index` on top
  // of that page's list. Neither throws: a seal the package cannot give up costs its stamp and
  // nothing else.
  void load_seals();
  void append_seals(ofd::DisplayList& list, int index) const;
  // The page's size in DIP: the box its laid-out content was measured with when it has been laid
  // out, and the box Document.xml declares for it otherwise.
  float page_width_dip(int index) const;
  float page_height_dip(int index) const;
  void invalidate() const;

  // Device-bound objects: created together, thrown away together, because a cached bitmap
  // belongs to the resource domain of the device that made it.
  void create_device_objects();
  void release_device_objects() noexcept;
  // The font provider and the image cache, rebuilt on the current device; both are
  // document-scoped as well -- font registrations are append-only and image entries are keyed
  // by resource id -- so a new document must not inherit the previous one's.
  void create_render_objects();

  void create_swap_chain(int width, int height);
  HRESULT resize_swap_chain(int width, int height) noexcept;

  HRESULT paint_frame();
  HRESULT paint_pages();
  bool recreate_device();
};

// The control object behind the opaque handle. The C API hands the core itself out, so the two
// are the same address.
inline ViewCore* core_of(ofd_view* handle) noexcept {
  return reinterpret_cast<ViewCore*>(handle);
}

// Paints one page into an offscreen bitmap the CPU can read: a target bitmap on the view's own
// device context, copied into a CPU-readable bitmap and mapped -- the path the renderer's pixel
// tests read back through. `zoom` is the caller's, not the view's, and the view's DPI is
// applied on top of it, so the bitmap is what the control would show at that zoom. The result
// is `*w` by `*h` pixels, `*stride` bytes per row of a tightly packed 32bpp PBGRA buffer (the
// byte order a 0xAARRGGBB word stores), cleared to `background_argb` first -- opaque white,
// which is what the export API hands a host that prints.
//
// Returns false -- with the out parameters zeroed and the buffer empty -- when there is no
// document, the page is out of range, or Direct2D fails. Unused by the control itself; this is
// what the export API wraps and what the control's tests assert on.
bool render_page_to_bitmap(ViewCore& view, int page, float zoom, int* w, int* h, int* stride,
                           std::vector<std::uint8_t>* out,
                           std::uint32_t background_argb = 0xFFFFFFFFu);

}  // namespace ofd::ui
