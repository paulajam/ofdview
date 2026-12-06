// The public C API: the only entry points the outside world has into the control.
//
// This file holds no policy of its own. It reads the caller's options, calls the ViewCore and
// turns an exception into an ofd_status -- the boundary is exception-free on purpose, because
// a C caller has nowhere to catch one. Every exported function is wrapped that way, including
// the ones whose return type cannot carry a status: they answer 0, null or an empty string.

#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include <objbase.h>

#include "ofd/package.hpp"
#include "ofd/schema/read.hpp"
#include "render/backend.hpp"
#include "render/d2d_renderer.hpp"  // RenderError
#include "view/view_internal.hpp"

namespace {

using ofd::ui::ViewCore;

// The backend OFDVIEW_BACKEND names, or nullopt: the no-API path a test run and a diagnosis in the
// field take, because a control's backend is settled by its options and nothing else. Lower case,
// the way the OFD_EVENT_BACKEND_SELECTED message spells the name.
std::optional<ofd::render::BackendKind> backend_from_environment() {
  // Enough for the longest name either backend has and then some: a value that does not fit is not
  // one of them.
  constexpr DWORD kCapacity = 16;
  wchar_t name[kCapacity] = {};
  const DWORD length = ::GetEnvironmentVariableW(L"OFDVIEW_BACKEND", name, kCapacity);
  if (length == 0 || length >= kCapacity) {
    return std::nullopt;
  }
  const std::wstring_view configured(name, length);
  if (configured == L"gdiplus") {
    return ofd::render::BackendKind::GdiPlus;
  }
  if (configured == L"direct2d") {
    return ofd::render::BackendKind::Direct2D;
  }
  return std::nullopt;
}

// Reads the caller's options structure, honouring struct_size: a field past the end of what
// the caller's header knows about is past the end of what it allocated, so it keeps the
// default instead of being read.
ofd::ui::ViewOptions resolve_options(const ofd_view_options* options) {
  ofd::ui::ViewOptions resolved;
  std::uint32_t requested_backend = static_cast<std::uint32_t>(OFD_BACKEND_AUTO);
  if (options != nullptr) {
    const std::size_t known = options->struct_size;
    if (known >= offsetof(ofd_view_options, background_argb) + sizeof(std::uint32_t) &&
        options->background_argb != 0) {
      // 0 is not a colour a host can mean: the surface is opaque, so the only thing alpha 0 could
      // ask for is a frame that shows nothing, and the RGB half of it -- black -- is spelled
      // 0xFF000000. What it does mean in practice is the zero-filled structure, which is how a
      // host asks for the defaults; taken literally it would paint every page black.
      resolved.background_argb = options->background_argb;
    }
    if (known >= offsetof(ofd_view_options, page_gap_dip) + sizeof(std::uint32_t)) {
      resolved.page_gap_dip = static_cast<float>(options->page_gap_dip);
    }
    if (known >= offsetof(ofd_view_options, backend) + sizeof(std::uint32_t)) {
      requested_backend = options->backend;
    }
  }
  if (requested_backend == static_cast<std::uint32_t>(OFD_BACKEND_DIRECT2D)) {
    // A host that named a backend gets that one or a refusal: what it named may be what it is
    // required to run, so the other backend would be a worse answer than none.
    resolved.backend_kind = ofd::render::BackendKind::Direct2D;
    resolved.allow_backend_fallback = false;
  } else if (requested_backend == static_cast<std::uint32_t>(OFD_BACKEND_GDIPLUS)) {
    resolved.backend_kind = ofd::render::BackendKind::GdiPlus;
    resolved.allow_backend_fallback = false;
  } else {
    // AUTO, and any value this build does not know -- a caller built against a header that added a
    // backend is given a control rather than a refusal. Direct2D is the preferred one, and the
    // fallback to GDI+ is what a machine without it gets; the environment may name the backend
    // instead, which is how a test run covers both.
    resolved.backend_kind =
        backend_from_environment().value_or(ofd::render::BackendKind::Direct2D);
    resolved.allow_backend_fallback = true;
  }
  return resolved;
}

// An ofd_backend for a backend the control made. `kind` is what a live backend answers, so it is
// one of the two a backend can be, never AUTO.
ofd_backend public_backend(ofd::render::BackendKind kind) noexcept {
  return kind == ofd::render::BackendKind::GdiPlus ? OFD_BACKEND_GDIPLUS : OFD_BACKEND_DIRECT2D;
}

ofd_status open_view(ViewCore* core, const wchar_t* utf16_path) {
  if (core == nullptr || utf16_path == nullptr) {
    return OFD_E_INVALID_ARG;
  }
  try {
    core->open(utf16_path);
    return OFD_OK;
  } catch (const ofd::ui::OpenError& error) {
    // The file could not be read at all.
    core->last_error = error.what();
    return OFD_E_OPEN_FAILED;
  } catch (const ofd::PackageError& error) {
    // It was read, and it is not an OFD package.
    core->last_error = error.what();
    return OFD_E_PARSE_FAILED;
  } catch (const ofd::schema::SchemaError& error) {
    core->last_error = error.what();
    return OFD_E_PARSE_FAILED;
  } catch (const std::bad_alloc&) {
    core->last_error = "out of memory while opening the document";
    return OFD_E_NO_MEMORY;
  } catch (const ofd::render::RenderError& error) {
    // The package was fine; the graphics objects the control needs to paint it were not.
    core->last_error = error.what();
    return OFD_E_RENDER_FAILED;
  } catch (const std::exception& error) {
    core->last_error = error.what();
    return OFD_E_OPEN_FAILED;
  }
}

// Records a failure the way the API reports it: the text of the exception that carried it, or
// a fixed sentence for the exceptions that carry none.
void note_failure(ViewCore* core, const char* fallback) noexcept {
  try {
    core->last_error = fallback;
  } catch (...) {
  }
}

}  // namespace

extern "C" {

ofd_status ofd_view_create(HWND parent, const ofd_view_options* options, ofd_view** out) {
  if (out == nullptr) {
    return OFD_E_INVALID_ARG;
  }
  *out = nullptr;
  if (parent == nullptr || ::IsWindow(parent) == FALSE) {
    return OFD_E_INVALID_ARG;
  }
  try {
    ofd::ui::ViewCore* const core = ViewCore::create(parent, resolve_options(options));
    *out = reinterpret_cast<ofd_view*>(core);
    return OFD_OK;
  } catch (const ofd::ui::BackendUnavailable&) {
    // The backend the control was to paint with could not be made, which for a request that named
    // one is its own answer: there is no view yet, so there is no last error to read it from.
    return OFD_E_BACKEND_UNAVAILABLE;
  } catch (const std::bad_alloc&) {
    return OFD_E_NO_MEMORY;
  } catch (...) {
    // The device or the window could not be made, and there is no view to record why on.
    return OFD_E_RENDER_FAILED;
  }
}

void ofd_view_destroy(ofd_view* view) {
  try {
    ViewCore* const core = ofd::ui::core_of(view);
    if (core == nullptr) {
      return;
    }
    // The one mutating function that had no thread check: what it releases is what the paint
    // path reads, and DestroyWindow refuses to destroy another thread's window anyway.
    assert(core->hwnd == nullptr ||
           ::GetWindowThreadProcessId(core->hwnd, nullptr) == ::GetCurrentThreadId());
    if (core->hwnd != nullptr) {
      // The window goes first and runs WM_NCDESTROY synchronously, which clears hwnd and
      // releases what belongs to it. DestroyWindow fails instead when it is called from a
      // thread that does not own the window, which leaves both alone rather than freeing
      // underneath a window that is still alive.
      ::DestroyWindow(core->hwnd);
      if (core->hwnd != nullptr) {
        return;
      }
    }
    delete core;
  } catch (...) {
  }
}

HWND ofd_view_hwnd(ofd_view* view) {
  ViewCore* const core = ofd::ui::core_of(view);
  return core != nullptr ? core->hwnd : nullptr;
}

ofd_backend ofd_view_backend(ofd_view* view) {
  const ViewCore* const core = ofd::ui::core_of(view);
  if (core == nullptr || core->backend == nullptr) {
    // No control, no backend: the value that means nothing was chosen is what a null handle gets.
    // A view that was created always has its backend -- one that could not be made is no view.
    return OFD_BACKEND_AUTO;
  }
  return public_backend(core->backend->kind());
}

ofd_status ofd_view_open(ofd_view* view, const wchar_t* utf16_path) {
  try {
    return open_view(ofd::ui::core_of(view), utf16_path);
  } catch (...) {
    return OFD_E_OPEN_FAILED;
  }
}

void ofd_view_close(ofd_view* view) {
  ViewCore* const core = ofd::ui::core_of(view);
  if (core == nullptr) {
    return;
  }
  try {
    core->close();
  } catch (const std::exception& error) {
    note_failure(core, error.what());
  } catch (...) {
    note_failure(core, "the document could not be closed");
  }
}

int ofd_view_page_count(ofd_view* view) {
  ViewCore* const core = ofd::ui::core_of(view);
  return core != nullptr ? core->page_count() : 0;
}

ofd_status ofd_view_go_to_page(ofd_view* view, int index0) {
  ViewCore* const core = ofd::ui::core_of(view);
  if (core == nullptr) {
    return OFD_E_INVALID_ARG;
  }
  try {
    core->go_to_page(index0);
    return OFD_OK;
  } catch (const std::invalid_argument&) {
    note_failure(core, "no document is open");
    return OFD_E_INVALID_ARG;
  } catch (const std::out_of_range& error) {
    note_failure(core, error.what());
    return OFD_E_INVALID_ARG;
  } catch (...) {
    note_failure(core, "the page could not be shown");
    return OFD_E_RENDER_FAILED;
  }
}

int ofd_view_current_page(ofd_view* view) {
  ViewCore* const core = ofd::ui::core_of(view);
  return core != nullptr ? core->current_page : 0;
}

void ofd_view_set_zoom(ofd_view* view, float zoom) {
  ViewCore* const core = ofd::ui::core_of(view);
  if (core == nullptr) {
    return;
  }
  try {
    core->set_zoom(zoom);
  } catch (...) {
    note_failure(core, "the zoom could not be set");
  }
}

float ofd_view_zoom(ofd_view* view) {
  ViewCore* const core = ofd::ui::core_of(view);
  return core != nullptr ? core->zoom : 1.0f;
}

ofd_status ofd_view_fit(ofd_view* view, ofd_fit_mode mode) {
  ViewCore* const core = ofd::ui::core_of(view);
  if (core == nullptr) {
    return OFD_E_INVALID_ARG;
  }
  try {
    core->fit(mode);
    return OFD_OK;
  } catch (const std::invalid_argument&) {
    note_failure(core, "unknown fit mode");
    return OFD_E_INVALID_ARG;
  } catch (...) {
    note_failure(core, "the page could not be fitted");
    return OFD_E_RENDER_FAILED;
  }
}

const char* ofd_view_last_error(ofd_view* view) {
  ViewCore* const core = ofd::ui::core_of(view);
  return core != nullptr ? core->last_error.c_str() : "";
}

void ofd_view_set_event_callback(ofd_view* view, ofd_event_cb callback, void* user) {
  ViewCore* const core = ofd::ui::core_of(view);
  if (core == nullptr) {
    return;
  }
  core->set_event_callback(callback, user);
}

ofd_status ofd_view_render_to_bitmap(ofd_view* view, int index0, float zoom, ofd_bitmap* out) {
  if (out == nullptr) {
    return OFD_E_INVALID_ARG;
  }
  *out = ofd_bitmap{};
  ViewCore* const core = ofd::ui::core_of(view);
  if (core == nullptr) {
    return OFD_E_INVALID_ARG;
  }
  // A page the document does not have and a zoom outside the control's own range -- ofd::ui's
  // kMinZoom through kMaxZoom, what ofd_view_set_zoom() clamps to -- are the caller's mistake
  // rather than a failure to draw, which is the status ofd_view_go_to_page() answers an index
  // outside the document with as well.
  if (!std::isfinite(zoom) || zoom < ofd::ui::kMinZoom || zoom > ofd::ui::kMaxZoom ||
      !core->package || index0 < 0 || index0 >= core->page_count()) {
    note_failure(core, "the page could not be rendered: no such page, or no such zoom");
    return OFD_E_INVALID_ARG;
  }
  try {
    // The same render the control's paint and its tests go through, over the same backend: a page
    // on white, in premultiplied B,G,R,A order.
    ofd::render::Bitmap rendered;
    if (!core->render_page_bitmap(index0, zoom, &rendered)) {
      // render_page_bitmap records why the backend could not make the bitmap, which says more than
      // a fixed sentence; the sentence is for a failure that arrived with no reason of its own.
      if (core->last_error.empty()) {
        note_failure(core, "the page could not be rendered");
      }
      return OFD_E_RENDER_FAILED;
    }
    // The COM task allocator: the buffer is freed with CoTaskMemFree, which is what
    // ofd_view_free_bitmap() does, and the one a host hands over if it takes the pixels into
    // something of its own.
    void* const buffer = ::CoTaskMemAlloc(rendered.pixels.size());
    if (buffer == nullptr) {
      note_failure(core, "out of memory while exporting the page");
      return OFD_E_NO_MEMORY;
    }
    std::memcpy(buffer, rendered.pixels.data(), rendered.pixels.size());
    out->width = static_cast<std::uint32_t>(rendered.width);
    out->height = static_cast<std::uint32_t>(rendered.height);
    out->stride = static_cast<std::uint32_t>(rendered.stride);
    // The DPI the pixel count came out of: the control's own, times the zoom asked for. A host
    // that prints at that resolution gets the page at its real size -- 1191 pixels across is
    // 210 mm at the 144 DPI a 150% display exports at, and 315 mm printed as if it were 96.
    out->dpi = core->raster_dpi(zoom);
    out->pixels = static_cast<std::uint8_t*>(buffer);
    return OFD_OK;
  } catch (const std::bad_alloc&) {
    note_failure(core, "out of memory while exporting the page");
    return OFD_E_NO_MEMORY;
  } catch (...) {
    note_failure(core, "the page could not be exported");
    return OFD_E_RENDER_FAILED;
  }
}

void ofd_view_free_bitmap(ofd_bitmap* bitmap) {
  if (bitmap == nullptr) {
    return;
  }
  if (bitmap->pixels != nullptr) {
    ::CoTaskMemFree(bitmap->pixels);
  }
  *bitmap = ofd_bitmap{};
}

}  // extern "C"
