#pragma once

// The decoded-image cache: every image a page references decoded once into a Direct2D
// bitmap, kept between repaints and dropped again once the budget for them is spent.
//
// The bitmaps are created on the device's context, so they belong to the same resource
// domain as everything else drawn with that device. A cache outlives neither the device
// it was built from nor, in practice, the page: a renderer borrows it, asks it for a
// bitmap while painting, and hands it back with the next get().

#include <cstddef>
#include <list>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include <d2d1_1.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "render/d2d_device.hpp"

namespace ofd::render {

class ImageCache {
 public:
  // `budget_bytes` is a soft cap on the bitmap memory kept resident, counted as four bytes
  // per decoded pixel. `dev` must outlive the cache and must already have initialised COM,
  // which D2dDevice::create() does.
  ImageCache(D2dDevice& dev, std::size_t budget_bytes = 64u * 1024 * 1024);

  // The bitmap for `resource_id`, decoding `encoded` when the cache does not hold it yet.
  // `white_is_transparent` asks for the near-white pixels to be dropped while decoding -- a seal
  // impression's paper -- and is part of the cache key, because the same file keyed and unkeyed is
  // two different bitmaps.
  // The result is owned by the cache and stays valid until the cache next evicts that
  // entry, so a renderer draws with it immediately and keeps no copy. `encoded` may be
  // empty on a hit -- nothing is decoded a second time -- and a file that cannot be
  // decoded answers nullptr instead of throwing, because a damaged image must not cost the
  // rest of the page.
  ID2D1Bitmap* get(std::string_view resource_id, std::span<const std::byte> encoded,
                   bool white_is_transparent = false);

  // Bitmap bytes currently resident. The entry just handed out is included even when it
  // alone exceeds the budget: the cap is soft, and a picture that does not fit is still a
  // picture the caller asked for.
  std::size_t used_bytes() const noexcept { return used_bytes_; }

 private:
  struct Entry {
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
    std::size_t bytes{0};
    std::list<std::string>::iterator order;  // this entry's place in lru_, newest first
  };

  Microsoft::WRL::ComPtr<ID2D1Bitmap> decode(std::span<const std::byte> encoded,
                                             bool white_is_transparent);
  void evict_oldest();

  D2dDevice& device_;
  std::size_t budget_bytes_;
  std::size_t used_bytes_{0};
  Microsoft::WRL::ComPtr<IWICImagingFactory> wic_;
  std::list<std::string> lru_;
  std::unordered_map<std::string, Entry> entries_;
};

}  // namespace ofd::render
