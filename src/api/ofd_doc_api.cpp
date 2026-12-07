// The public document API: the only entry points a caller without a window has into the viewer.
//
// This file holds no policy of its own. It reads the caller's options, calls the DocCore and turns
// an exception into an ofd_status -- the boundary is exception-free on purpose, because a C caller
// has nowhere to catch one. Every exported function is wrapped that way, including the ones whose
// return type cannot carry a status: they answer 0, null or an empty string.

#include <objbase.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "doc/doc_core.hpp"
#include "ofd/schema/read.hpp"
#include "ofdview/ofd_doc.h"
#include "render/backend.hpp"

namespace {

using ofd::doc::DocCore;
using ofd::doc::PageCore;
using ofd::doc::Surface;

// One thread's library state: the references ofd_init() keeps, the backend it settled, and the last
// failure. Thread-local because the backend is -- the COM apartment a rasteriser is made on is the
// calling thread's -- and because two threads' documents share nothing but the package format.
struct ThreadState {
  int references{0};
  ofd::render::BackendKind backend_kind{ofd::render::BackendKind::Direct2D};
  bool allow_backend_fallback{true};
  ofd_status last_status{OFD_OK};
  std::string last_message;
};

thread_local ThreadState g_thread;

// The documents that are open, so that a page handle whose document has been closed is refused
// rather than followed into freed memory, and so that closing a document twice does nothing. The
// rule is still the header's -- pages are closed before their document -- but a caller that breaks
// it gets a status instead of a crash. The container is process-wide because handles cross threads
// only in the sense that they must not.
std::mutex& live_mutex() {
  static std::mutex guard;
  return guard;
}

std::unordered_set<const DocCore*>& live_documents() {
  static std::unordered_set<const DocCore*> live;
  return live;
}

void register_document(const DocCore* document) {
  const std::lock_guard<std::mutex> lock(live_mutex());
  live_documents().insert(document);
}

bool forget_document(const DocCore* document) {
  const std::lock_guard<std::mutex> lock(live_mutex());
  return live_documents().erase(document) != 0;
}

bool live(const DocCore* document) {
  if (document == nullptr) {
    return false;
  }
  const std::lock_guard<std::mutex> lock(live_mutex());
  return live_documents().count(document) != 0;
}

// Records a failure the way the API reports one: the status goes into the thread's last error and
// the text into its message. Never throws -- a message that cannot be allocated leaves the thread's
// previous one alone -- because it runs while an exception is being handled.
ofd_status failure(ofd_status status, const char* text) noexcept {
  g_thread.last_status = status;
  try {
    g_thread.last_message = text != nullptr ? text : "";
  } catch (...) {
  }
  return status;
}

ofd_status failure(ofd_status status, std::string text) noexcept {
  g_thread.last_status = status;
  try {
    g_thread.last_message = std::move(text);
  } catch (...) {
  }
  return status;
}

// A call that succeeded, which is also what clears the thread's last error: the pair describes the
// most recent call, not the most recent call that happened to fail.
ofd_status success() noexcept {
  g_thread.last_status = OFD_OK;
  g_thread.last_message.clear();
  return OFD_OK;
}

// Runs `body` and turns whatever escapes it into a status. `fallback` is the status of an exception
// this layer does not name -- a backend's own failure, for instance -- and every status the body
// returns is the body's own.
template <typename Body>
ofd_status guard(ofd_status fallback, Body&& body) noexcept {
  try {
    return body();
  } catch (const std::bad_alloc&) {
    return failure(OFD_E_NO_MEMORY, "out of memory");
  } catch (const ofd::doc::DocOpenError& error) {
    // The file could not be read at all.
    return failure(OFD_E_OPEN_FAILED, error.what());
  } catch (const ofd::doc::BackendUnavailable& error) {
    return failure(OFD_E_BACKEND_UNAVAILABLE, error.what());
  } catch (const ofd::PackageError& error) {
    // It was read, and it is not an OFD package.
    return failure(OFD_E_PARSE_FAILED, error.what());
  } catch (const ofd::schema::SchemaError& error) {
    return failure(OFD_E_PARSE_FAILED, error.what());
  } catch (const std::out_of_range& error) {
    // An index the document does not have: the caller's to fix, whichever call reached the layer
    // below without checking it first.
    return failure(OFD_E_INVALID_ARG, error.what());
  } catch (const std::invalid_argument& error) {
    return failure(OFD_E_INVALID_ARG, error.what());
  } catch (const std::exception& error) {
    return failure(fallback, error.what());
  } catch (...) {
    return failure(fallback, "unknown failure");
  }
}

// The backend this thread settled on, as the request DocCore::open_* takes.
ofd::doc::BackendRequest thread_backend() noexcept {
  ofd::doc::BackendRequest request;
  request.kind = g_thread.backend_kind;
  request.allow_fallback = g_thread.allow_backend_fallback;
  return request;
}

// The request the caller's ofd_init_options names: AUTO -- and any value this build does not know
// -- when the structure is absent or older than its `backend` field.
std::uint32_t requested_backend(const ofd_init_options* options) noexcept {
  if (options == nullptr) {
    return static_cast<std::uint32_t>(OFD_BACKEND_AUTO);
  }
  if (options->struct_size < offsetof(ofd_init_options, backend) + sizeof(std::uint32_t)) {
    return static_cast<std::uint32_t>(OFD_BACKEND_AUTO);
  }
  return options->backend;
}

DocCore* document_of(ofd_doc* handle) noexcept {
  auto* const document = reinterpret_cast<DocCore*>(handle);
  return live(document) ? document : nullptr;
}

PageCore* page_of(ofd_page* handle) noexcept {
  auto* const page = reinterpret_cast<PageCore*>(handle);
  if (page == nullptr || !live(page->document)) {
    return nullptr;
  }
  return page;
}

// A caller's surface as the renderer reads it. The caller's own area and stride are already
// validated by ofd_surface_init(), so what is left is the copy.
Surface surface_of(const ofd_surface& surface) noexcept {
  return Surface{surface.pixels, surface.width, surface.height, surface.stride};
}

ofd_status open_document(std::unique_ptr<DocCore> document, ofd_doc** out) {
  if (out == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no place to put the document");
  }
  *out = nullptr;
  if (g_thread.references <= 0) {
    return failure(OFD_E_INVALID_ARG, "ofd_init() has not been called on this thread");
  }
  // Registered before it is handed out, so that a page handle it gives out later is answerable.
  register_document(document.get());
  *out = reinterpret_cast<ofd_doc*>(document.release());
  return success();
}

}  // namespace

extern "C" {

ofd_status ofd_init(const ofd_init_options* options) {
  const std::uint32_t requested = requested_backend(options);
  const ofd::render::BackendChoice choice = ofd::render::choose_backend(requested);
  const bool named = requested == static_cast<std::uint32_t>(OFD_BACKEND_DIRECT2D) ||
                     requested == static_cast<std::uint32_t>(OFD_BACKEND_GDIPLUS);
  if (g_thread.references > 0) {
    // The backend is settled by the thread's first init: what draws the documents it already has
    // cannot change under them. Repeating the request, or asking for AUTO -- which means "whatever
    // this thread settled" -- is the shape a caller that inits twice has.
    if (named && choice.kind != g_thread.backend_kind) {
      return failure(OFD_E_INVALID_ARG,
                     "the backend of this thread is already settled, and a document cannot change "
                     "the rasteriser it is drawn with");
    }
  } else {
    g_thread.backend_kind = choice.kind;
    g_thread.allow_backend_fallback = choice.allow_fallback;
  }
  ++g_thread.references;
  return success();
}

void ofd_shutdown(void) {
  if (g_thread.references > 0) {
    --g_thread.references;
  }
}

ofd_status ofd_doc_open(const wchar_t* utf16_path, ofd_doc** out) {
  if (out == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no place to put the document");
  }
  *out = nullptr;
  if (utf16_path == nullptr) {
    return failure(OFD_E_INVALID_ARG, "the document path is null");
  }
  if (g_thread.references <= 0) {
    return failure(OFD_E_INVALID_ARG, "ofd_init() has not been called on this thread");
  }
  return guard(OFD_E_OPEN_FAILED, [utf16_path, out] {
    return open_document(DocCore::open_path(utf16_path, thread_backend()), out);
  });
}

ofd_status ofd_doc_open_memory(const void* bytes, size_t length, ofd_doc** out) {
  if (out == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no place to put the document");
  }
  *out = nullptr;
  if (bytes == nullptr) {
    return failure(OFD_E_INVALID_ARG, "the document bytes are null");
  }
  if (g_thread.references <= 0) {
    return failure(OFD_E_INVALID_ARG, "ofd_init() has not been called on this thread");
  }
  return guard(OFD_E_OPEN_FAILED, [bytes, length, out] {
    const auto* const first = static_cast<const std::byte*>(bytes);
    return open_document(
        DocCore::open_memory(std::vector<std::byte>(first, first + length), thread_backend()), out);
  });
}

void ofd_doc_close(ofd_doc* doc) {
  // Forgetting it first is what makes a second close, and a page handle it handed out, answer
  // rather than touch freed memory.
  auto* const document = reinterpret_cast<DocCore*>(doc);
  if (document != nullptr && forget_document(document)) {
    delete document;
  }
}

int ofd_doc_page_count(const ofd_doc* doc) {
  auto* const document = document_of(const_cast<ofd_doc*>(doc));
  return document != nullptr ? document->page_count() : 0;
}

ofd_status ofd_doc_page_size(const ofd_doc* doc, int index0, double* width_pt, double* height_pt) {
  auto* const document = document_of(const_cast<ofd_doc*>(doc));
  if (document == nullptr || width_pt == nullptr || height_pt == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no document, or no place to put the size");
  }
  if (index0 < 0 || index0 >= document->page_count()) {
    return failure(OFD_E_INVALID_ARG, "page index out of range");
  }
  return guard(OFD_E_PARSE_FAILED, [document, index0, width_pt, height_pt] {
    document->page_size_pt(index0, width_pt, height_pt);
    return success();
  });
}

ofd_backend ofd_doc_backend(const ofd_doc* doc) {
  auto* const document = document_of(const_cast<ofd_doc*>(doc));
  if (document == nullptr) {
    return OFD_BACKEND_AUTO;
  }
  return document->backend_kind() == ofd::render::BackendKind::GdiPlus ? OFD_BACKEND_GDIPLUS
                                                                     : OFD_BACKEND_DIRECT2D;
}

ofd_status ofd_page_open(ofd_doc* doc, int index0, ofd_page** out) {
  if (out == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no place to put the page");
  }
  *out = nullptr;
  DocCore* const document = document_of(doc);
  if (document == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no document to take a page from");
  }
  if (index0 < 0 || index0 >= document->page_count()) {
    return failure(OFD_E_INVALID_ARG, "page index out of range");
  }
  return guard(OFD_E_PARSE_FAILED, [document, index0, out] {
    // Laid out here, so that a page the package cannot read is refused at the open rather than at
    // the first render, and so that the first render is not the one that pays for the layout.
    document->page_list(index0);
    auto page = std::make_unique<PageCore>(PageCore{document, index0});
    *out = reinterpret_cast<ofd_page*>(page.release());
    return success();
  });
}

void ofd_page_close(ofd_page* page) { delete reinterpret_cast<PageCore*>(page); }

ofd_status ofd_page_size(const ofd_page* page, double* width_pt, double* height_pt) {
  auto* const opened = page_of(const_cast<ofd_page*>(page));
  if (opened == nullptr || width_pt == nullptr || height_pt == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no page, or no place to put the size");
  }
  return guard(OFD_E_PARSE_FAILED, [opened, width_pt, height_pt] {
    opened->document->page_size_pt(opened->index0, width_pt, height_pt);
    return success();
  });
}

const char* ofd_page_report(const ofd_page* page) {
  auto* const opened = page_of(const_cast<ofd_page*>(page));
  if (opened == nullptr) {
    return "";
  }
  try {
    opened->document->page_list(opened->index0, &opened->report);
    success();
  } catch (...) {
    // A page that cannot be read has nothing to say about how it was read; the thread's last error
    // is the answer, the way it is for every other call that cannot return one.
    opened->report.clear();
    g_thread.last_status = OFD_E_PARSE_FAILED;
  }
  return opened->report.c_str();
}

ofd_status ofd_page_render(ofd_page* page, ofd_surface* surface, int left, int top, int width,
                           int height, int rotate) {
  auto* const opened = page_of(page);
  if (opened == nullptr || surface == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no page, or no surface to draw on");
  }
  return guard(OFD_E_RENDER_FAILED, [opened, surface, left, top, width, height, rotate] {
    std::string error;
    const ofd::doc::RenderResult drawn =
        ofd::doc::render_surface(*opened->document, *opened, surface_of(*surface), left, top, width,
                                 height, rotate, &error);
    switch (drawn) {
      case ofd::doc::RenderResult::Drawn:
        return success();
      case ofd::doc::RenderResult::InvalidArgument:
        return failure(OFD_E_INVALID_ARG, error);
      case ofd::doc::RenderResult::BackendFailed:
        break;
    }
    return failure(OFD_E_RENDER_FAILED, error.empty() ? "the page could not be rendered" : error);
  });
}

ofd_status ofd_surface_init(ofd_surface* surface, void* pixels, int width, int height, int stride) {
  if (surface == nullptr || pixels == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no surface, or no pixels to point it at");
  }
  if (width <= 0 || height <= 0) {
    return failure(OFD_E_INVALID_ARG, "the surface has no area");
  }
  const int row = stride > 0 ? stride : width * 4;
  if (row < width * 4) {
    return failure(OFD_E_INVALID_ARG, "the surface stride is shorter than a row");
  }
  surface->pixels = static_cast<std::uint8_t*>(pixels);
  surface->width = width;
  surface->height = height;
  surface->stride = row;
  return success();
}

ofd_status ofd_surface_alloc(ofd_surface* surface, int width, int height) {
  if (surface == nullptr) {
    return failure(OFD_E_INVALID_ARG, "no surface to fill");
  }
  *surface = ofd_surface{};
  if (width <= 0 || height <= 0) {
    return failure(OFD_E_INVALID_ARG, "the surface has no area");
  }
  const auto bytes = static_cast<std::uint64_t>(width) * 4u * static_cast<std::uint64_t>(height);
  if (bytes > static_cast<std::uint64_t>(SIZE_MAX)) {
    return failure(OFD_E_NO_MEMORY, "the surface is larger than this process can address");
  }
  void* const pixels = ::CoTaskMemAlloc(static_cast<SIZE_T>(bytes));
  if (pixels == nullptr) {
    return failure(OFD_E_NO_MEMORY, "out of memory for the surface's pixels");
  }
  surface->pixels = static_cast<std::uint8_t*>(pixels);
  surface->width = width;
  surface->height = height;
  surface->stride = width * 4;
  return success();
}

void ofd_surface_free(ofd_surface* surface) {
  if (surface == nullptr) {
    return;
  }
  if (surface->pixels != nullptr) {
    ::CoTaskMemFree(surface->pixels);
  }
  *surface = ofd_surface{};
}

ofd_status ofd_last_error(void) { return g_thread.last_status; }

const char* ofd_last_error_message(void) { return g_thread.last_message.c_str(); }

}  // extern "C"
