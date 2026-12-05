#pragma once

// The decoded-image cache: every image a page references is decoded once into an IWICBitmap and
// kept between repaints, and dropped again once the budget for them is spent. The decoded pixels
// are the cache's own; a Direct2D bitmap made from them belongs to one render target, because a
// Direct2D 1.0 bitmap is only usable by the target that created it.
//
// So the cache serves one target at a time: set_target() is what a caller says before it draws,
// and a different target drops every Direct2D bitmap while keeping the decoded pixels. A caller
// that lets a target go without calling clear_target() first leaves the cache pointing at it --
// set_target() compares pointers, and a recycled one would look like the same target -- so every
// owner of a target releases it before it dies, which is what the backend's release_target() and
// the exporter's scope guard do.

#include <cstddef>
#include <list>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>

namespace ofd::render {

class D2dFactory;

class ImageCache {
 public:
  // `factory` must outlive the cache: its WIC factory is what the pictures are decoded through.
  // `budget_bytes` is a soft cap on the decoded pixels kept resident, counted as four bytes per
  // decoded pixel.
  explicit ImageCache(D2dFactory& factory, std::size_t budget_bytes = 64u * 1024 * 1024);

  // The render target the cache hands bitmaps out for. A target different from the current one
  // drops every Direct2D bitmap and keeps the decoded pixels, because those bitmaps cannot be
  // drawn on it. Null means nothing is drawn: get() answers nullptr until a target is set.
  void set_target(ID2D1RenderTarget* target);
  // Drops every Direct2D bitmap, keeping the decoded pixels: what an exporter does when its own
  // target goes away.
  void clear_target() noexcept;
  // Drops everything, the current target included: what a cache being kept for the next document
  // gets. It never leaves a stale target behind.
  void clear();

  // The bitmap for `resource_id` on the current target, decoding `encoded` when the cache does
  // not hold it yet. `white_is_transparent` asks for the near-white pixels to be dropped while
  // decoding -- a seal impression's paper -- and is part of the cache key, because the same file
  // keyed and unkeyed is two different pictures.
  // The result is owned by the cache and stays valid until the cache next evicts that entry or
  // its target changes, so a renderer draws with it immediately and keeps no copy. `encoded` may
  // be empty on a hit -- nothing is decoded a second time -- and a file that cannot be decoded
  // answers nullptr instead of throwing, because a damaged image must not cost the rest of the
  // page.
  // `mask_id`/`mask_encoded` name the 二值图 that cuts the picture out (`ImageMask`), decoded
  // through this same cache and applied to the picture's pixels once. A mask is part of the cache
  // key: the same picture under two masks is two pictures.
  ID2D1Bitmap* get(std::string_view resource_id, std::span<const std::byte> encoded,
                   bool white_is_transparent = false, std::string_view mask_id = {},
                   std::span<const std::byte> mask_encoded = {});

  // Decoded bytes currently resident. The entry just handed out is included even when it alone
  // exceeds the budget: the cap is soft, and a picture that does not fit is still a picture the
  // caller asked for.
  std::size_t used_bytes() const noexcept { return used_bytes_; }

 private:
  struct Entry {
    // What was decoded once: 32bpp premultiplied BGRA, with the paper keyed out when it was
    // asked for. Every other target gets its own Direct2D bitmap made from these pixels.
    Microsoft::WRL::ComPtr<IWICBitmap> pixels;
    // The bitmap for the current target, made on first use and dropped when the target changes.
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
    std::size_t bytes{0};
    std::list<std::string>::iterator order;  // this entry's place in lru_, newest first
  };

  Microsoft::WRL::ComPtr<IWICBitmap> decode(std::span<const std::byte> encoded,
                                            bool white_is_transparent,
                                            std::span<const std::byte> mask_encoded);
  // Makes the current target's bitmap for `entry` if it has none yet. Never throws.
  ID2D1Bitmap* rasterise(Entry& entry) noexcept;
  void drop_bitmaps() noexcept;
  void evict_oldest();

  D2dFactory& factory_;
  std::size_t budget_bytes_;
  std::size_t used_bytes_{0};
  // Not owned: the backend owns its window target, an exporter its own.
  ID2D1RenderTarget* current_target_{nullptr};
  std::list<std::string> lru_;
  std::unordered_map<std::string, Entry> entries_;
};

}  // namespace ofd::render
