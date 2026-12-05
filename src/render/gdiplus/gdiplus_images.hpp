#pragma once

// The GDI+ image cache: every picture a page references decoded once into a Gdiplus::Image, kept
// between repaints and dropped again once the budget for them is spent.
//
// Pictures are decoded from the bytes the display list carries -- the layout pass read them out of
// the package -- so nothing here opens a file or an archive. A cache is owned by the backend, which
// is what starts GDI+ for the process; the images belong to no device and survive a surface being
// rebuilt, and a new document drops them with clear().

#include <cstddef>
#include <list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// gdiplus.h wants the OLE interfaces -- IStream, PROPID -- that WIN32_LEAN_AND_MEAN leaves out of
// windows.h.
#include <objidl.h>
#include <propidl.h>

#include <gdiplus.h>

namespace ofd::render {

class GdiPlusImages {
 public:
  // `budget_bytes` is a soft cap on the decoded pictures kept resident, counted as four bytes per
  // decoded pixel. GDI+ must already be running, which the backend that owns the cache sees to.
  explicit GdiPlusImages(std::size_t budget_bytes = 64u * 1024 * 1024);

  GdiPlusImages(const GdiPlusImages&) = delete;
  GdiPlusImages& operator=(const GdiPlusImages&) = delete;

  // The picture for `resource_id`, decoding `encoded` when the cache does not hold it yet. The
  // result is owned by the cache and stays valid until that entry is evicted or the cache is
  // cleared, so a renderer draws with it immediately and keeps no copy. `encoded` may be empty on a
  // hit -- nothing is decoded a second time -- and a file that cannot be decoded answers nullptr
  // instead of throwing, because a damaged picture must not cost the rest of the page.
  // `white_is_transparent` asks for the near-white pixels to be dropped while decoding -- a seal
  // impression's paper -- and is part of the cache key, because the same file keyed and unkeyed is
  // two different pictures.
  // `mask_id`/`mask_encoded` name the 二值图 that cuts the picture out (`ImageMask`), decoded
  // through this same cache and applied to the picture's pixels once. The mask is part of the
  // cache key: the same picture under two masks is two pictures.
  Gdiplus::Image* get(std::string_view resource_id, std::span<const std::byte> encoded,
                      bool white_is_transparent = false, std::string_view mask_id = {},
                      std::span<const std::byte> mask_encoded = {});

  // Drops every decoded picture: what a new document is drawn from, and what keeps the images of
  // the one before it from staying resident. A pointer get() handed out is dangling afterwards.
  void clear();

  // Decoded-picture bytes currently resident. The entry just handed out is included even when it
  // alone exceeds the budget: the cap is soft, and a picture that does not fit is still a picture
  // the caller asked for.
  std::size_t used_bytes() const noexcept { return used_bytes_; }

 private:
  struct Entry {
    std::unique_ptr<Gdiplus::Image> image;
    std::size_t bytes{0};
    std::list<std::string>::iterator order;  // this entry's place in lru_, newest first
  };

  std::unique_ptr<Gdiplus::Image> decode(std::span<const std::byte> encoded,
                                         bool white_is_transparent,
                                         std::span<const std::byte> mask_encoded) const;
  void evict_oldest();

  std::size_t budget_bytes_;
  std::size_t used_bytes_{0};
  std::list<std::string> lru_;
  std::unordered_map<std::string, Entry> entries_;
};

}  // namespace ofd::render
