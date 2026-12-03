#ifndef OFDVIEW_OFDVIEW_H
#define OFDVIEW_OFDVIEW_H

// The OFD viewer control: a Win32 child window that paints the pages of an open OFD
// document, and keeps the page index, the zoom and the fit mode the host asked for.
//
// The control is an ordinary child window of the host's own window. It never pumps
// messages, never creates a thread and never destroys itself: the host destroys it with
// ofd_view_destroy. Everything it needs it reads from its own messages (WM_PAINT, WM_SIZE,
// WM_DPICHANGED), so a host that forwards nothing still gets a working control.
//
// A view outlives its window. If the host destroys the control's window some other way -- by
// destroying its parent, which destroys the child with it -- the handle stays valid and keeps
// answering (a null hwnd, and the page count, page and zoom of the document that was open),
// and still has to be freed with ofd_view_destroy.
//
// Threading: the control is single-threaded, like every Win32 window it is. Every function
// here must be called on the thread that owns the control's window -- the thread that created
// the host's window, in practice -- because the state they write is the state the paint path
// reads and the window itself belongs to that thread. Calling from another thread is undefined
// behaviour; the mutating functions assert it in debug builds. ofd_view_destroy needs that
// thread too, because DestroyWindow refuses to destroy another thread's window.
//
// No function here throws: a failure comes back as an ofd_status, and the readable text of
// the most recent one is ofd_view_last_error. Paths are UTF-16.

#include <stdint.h>
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

// The control. One handle per window, opaque to the caller.
typedef struct ofd_view ofd_view;

// Everything the API can fail at. OFD_OK is 0 and every failure is positive, so a caller
// may test the result as a boolean.
typedef enum ofd_status {
  OFD_OK = 0,
  OFD_E_INVALID_ARG,
  OFD_E_OPEN_FAILED,
  OFD_E_PARSE_FAILED,
  OFD_E_UNSUPPORTED,
  OFD_E_NO_MEMORY,
  OFD_E_RENDER_FAILED
} ofd_status;

// How ofd_view_fit() sizes the current page.
typedef enum ofd_fit_mode {
  OFD_FIT_WIDTH = 0,  // the page fills the control's width
  OFD_FIT_PAGE,       // the whole page fits inside the control
  OFD_FIT_ACTUAL      // 100%, one DIP per pixel at 96 DPI
} ofd_fit_mode;

// How a control is configured when it is created.
//
// `struct_size` is sizeof(ofd_view_options) as the caller's copy of this header knows it. A
// field that lies past it keeps its default instead of being read, so a caller built against
// an older header stays compatible, and a newer one may append fields.
//
// `background_argb` is the colour behind the pages, 0xAARRGGBB; the default is opaque white.
// `page_gap_dip` is the space between two pages, in DIP; the default is 12.
typedef struct ofd_view_options {
  uint32_t struct_size;
  uint32_t background_argb;
  uint32_t page_gap_dip;
} ofd_view_options;

// Creates the control as a child of `parent`, at 0 by 0 in its client area: the host sizes and
// places it like any other child. `options` may be null, which means the defaults. On success
// *out is the new view; on failure it is null.
ofd_status ofd_view_create(HWND parent, const ofd_view_options* options, ofd_view** out);

// Destroys the control and its window. Passing null does nothing. Any pointer previously
// returned for this view, ofd_view_hwnd() included, is invalid afterwards. A view whose
// window is already gone (the host destroyed the parent) is still freed here, and its
// window is not touched.
void ofd_view_destroy(ofd_view* view);

// The control's window, so the host can size, place and show it. Null once the window is
// gone, which is what a host that destroyed its own window sees.
HWND ofd_view_hwnd(ofd_view* view);

// Opens the OFD package at `utf16_path`, replacing whatever document was open. Each failure
// class has its own status:
//
//   * OFD_E_OPEN_FAILED -- the file could not be read at all: absent, not a file, no access.
//   * OFD_E_PARSE_FAILED -- the file was read and is not a valid OFD package: not a ZIP
//     container, a missing, malformed or structurally invalid OFD.xml or Document.xml, a bad
//     PhysicalBox, a page without a BaseLoc.
//   * OFD_E_NO_MEMORY -- reading or laying out the document ran out of memory.
//   * OFD_E_RENDER_FAILED -- the package is fine and the graphics objects the control needs to
//     paint it could not be made.
//
// Either way the control is left as it was and the reason is in ofd_view_last_error(). Pages
// are laid out when they are first shown, so a page whose content is unreadable or malformed
// later is reported through ofd_view_last_error() alone -- painting carries no status.
ofd_status ofd_view_open(ofd_view* view, const wchar_t* utf16_path);

// Closes the open document, freeing its pages, fonts and images, and returns the zoom to 1.0.
// The control stays usable and reports no pages until another document is opened.
void ofd_view_close(ofd_view* view);

// How many pages the open document has; 0 when none is open.
int ofd_view_page_count(ofd_view* view);

// Shows page `index0`, counted from 0. An index outside the document is OFD_E_INVALID_ARG and
// leaves the current page alone.
ofd_status ofd_view_go_to_page(ofd_view* view, int index0);

// The page being shown, counted from 0; 0 when no document is open.
int ofd_view_current_page(ofd_view* view);

// Sets the zoom, 1.0 meaning 100%. The value is clamped to [0.1, 8.0], and setting it stops
// any fit mode from resizing the page again on the next WM_SIZE.
void ofd_view_set_zoom(ofd_view* view, float zoom);

// The zoom the control paints with, 1.0 meaning 100%.
float ofd_view_zoom(ofd_view* view);

// Sizes the page the way `mode` says and keeps it that way across resizes. OFD_FIT_ACTUAL
// clears that behaviour and returns the zoom to 1.0. An unknown mode is OFD_E_INVALID_ARG.
ofd_status ofd_view_fit(ofd_view* view, ofd_fit_mode mode);

// The readable text of the most recent failure, in UTF-8, or "" when nothing has failed. It
// stays valid until the next call that fails on this view.
const char* ofd_view_last_error(ofd_view* view);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // OFDVIEW_OFDVIEW_H
