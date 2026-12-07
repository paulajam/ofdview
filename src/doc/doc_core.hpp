#pragma once

// One open document with no window behind it: the package, the resources and the seals read from
// it, the rasteriser its pages are drawn with, and the pages laid out so far.
//
// This is what the document API hands out as ofd_doc. The control keeps its own model
// (src/view/view_internal.hpp) because a window, a scroll position, a fit mode and a zoom are a
// control's and none of them is a document's; what the two share is the page path, in
// ofd/page_layout.hpp, so a page laid out here is the page the control lays out.

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "ofd/page_layout.hpp"
#include "ofd/package.hpp"
#include "ofd/resources.hpp"
#include "render/backend.hpp"

namespace ofd::doc {

// The file could not be read at all -- absent, not a file, no access, truncated on the way in.
// Kept apart from PackageError, which means the bytes were read and are not a package, because the
// C API reports the two with different statuses.
struct DocOpenError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// The rasteriser this document asked for could not be made. The C API reports it as
// OFD_E_BACKEND_UNAVAILABLE; a document that named Direct2D is told it cannot have it rather than
// quietly getting the other one.
struct BackendUnavailable : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// Which rasteriser a document is opened with, and whether the other one will do when the first
// cannot be made: the C API's ofd_backend request, resolved.
struct BackendRequest {
  render::BackendKind kind{render::BackendKind::Direct2D};
  bool allow_fallback{true};
};

// One page drawn into: `height` rows of `width` pixels, four bytes each, rows `stride` bytes
// apart. The caller owns the pixels.
struct Surface {
  std::uint8_t* pixels{nullptr};
  int width{0};
  int height{0};
  int stride{0};
};

// One open document. It belongs to the thread that made it, and so do its pages: the backend's
// COM apartment and GDI+ state are the calling thread's.
class DocCore {
 public:
  // `path` is UTF-16. Throws DocOpenError when the file cannot be read, PackageError when it is
  // not a package, and BackendUnavailable when the rasteriser cannot be made.
  static std::unique_ptr<DocCore> open_path(const std::wstring& path,
                                            const BackendRequest& request);
  // The bytes are the whole file. Throws the same two failures a package and a backend can be.
  static std::unique_ptr<DocCore> open_memory(std::vector<std::byte> bytes,
                                             const BackendRequest& request);

  DocCore(const DocCore&) = delete;
  DocCore& operator=(const DocCore&) = delete;
  ~DocCore();

  int page_count() const noexcept;
  render::BackendKind backend_kind() const noexcept;
  render::Backend& backend() noexcept { return *backend_; }

  // The page's laid-out size in points, 1/72 inch: the box its own content was measured with,
  // which beats the `PageArea` Document.xml declares. Lays the page out if it is not laid out
  // yet. Throws PackageError when the page cannot be read.
  void page_size_pt(int index0, double* width_pt, double* height_pt);

  // The laid-out page, from the cache when it is there. `report`, when it is not null, receives
  // the page's one message -- what the control raises as an OFD_EVENT_ERROR for it -- and an empty
  // string when there is nothing to say. The reference is valid until the next page is laid out.
  const DisplayList& page_list(int index0, std::string* report = nullptr);

 private:
  DocCore(Package package, ResourceSet resources, SealSet seals,
          std::unique_ptr<render::Backend> backend);

  struct CachedPage {
    int index{-1};
    std::string report;
    DisplayList list;
  };
  // The reference page_list() may hand back for the newest page is the one this points at.
  const CachedPage* cached_page(int index0) const noexcept;

  Package package_;
  ResourceSet resources_;
  SealSet seals_;
  std::unique_ptr<render::Backend> backend_;
  // The last few laid-out pages, newest last, the way the control keeps them: a host that renders
  // one page many times, or asks its size after drawing it, pays for the layout once.
  std::vector<CachedPage> cache_;
};

// One open page: which page of which document. It holds no display list of its own -- the
// document's cache does -- so two handles for one page share one layout, and closing one of them
// costs nothing. A page must be closed before the document it came from.
struct PageCore {
  DocCore* document{nullptr};
  int index0{0};
  // The page's one message, kept here once a caller has asked for it, so the C API can answer a
  // pointer that outlives the call.
  std::string report;
};

// What render_surface() did. The two failures are kept apart because the C API reports them with
// different statuses: an argument the caller can fix, and a rasteriser that could not draw.
enum class RenderResult { Drawn, InvalidArgument, BackendFailed };

// Draws `page` into `surface`: the page's paper and its ink, scaled uniformly -- one factor for
// both axes -- to fit the `width` x `height` box whose top-left pixel is (`left`, `top`), rotated
// clockwise by `rotate` degrees (0, 90, 180 or 270), and clipped to the surface. The pixels the
// page covers are opaque white paper with the page's content on top; the rest of the surface is
// left exactly as it was, so a caller may tile several pages into one buffer.
//
// False with `*error` set when the page cannot be drawn -- a box or a surface with no area, a
// stride shorter than a row, a rotation that is not a quarter turn, a page of another document,
// or a backend that failed. Throws PackageError when the page cannot be read at all.
RenderResult render_surface(DocCore& document, const PageCore& page, const Surface& surface, int left,
                            int top, int width, int height, int rotate, std::string* error);

}  // namespace ofd::doc
