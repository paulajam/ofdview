#include "render/gdiplus/gdiplus_images.hpp"

#include <string>
#include <utility>

#include <shlwapi.h>

#include "render/image_mask.hpp"
#include <wrl/client.h>

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

// How near white a pixel has to be before a seal impression's paper is keyed out. A scanned paper
// is not exactly 255 after JPEG compression, and a colour the eye reads as paper is well above
// this; a stamp's own pale ink is below it.
constexpr BYTE kPaperThreshold = 245;

// The cache key: two decodes of the same file -- keyed and not, cut out by one mask or another --
// are two different pictures, so they cannot share an entry.
std::string cache_key(std::string_view resource_id, bool white_is_transparent,
                      std::string_view mask_id) {
  std::string key(resource_id);
  if (white_is_transparent) {
    key.push_back('\x01');
  }
  if (!mask_id.empty()) {
    key.push_back('\x02');
    key.append(mask_id);
  }
  return key;
}

// SHCreateMemStream makes a read-only IStream over a block of memory and takes the length as a
// UINT. The bytes it points at are the display list's own, which outlive the whole of the decode.
constexpr std::size_t kMaxStreamBytes = 0xFFFFFFFFu;

// The picture redrawn into a bitmap whose pixels a caller can read and write -- one known layout,
// whatever the decoded file was: a palette, 24-bit, 32-bit straight alpha and premultiplied all
// come out the same. Keying and masking both need the pixels, and a picture that cannot be
// redrawn answers null rather than being drawn as stored.
std::unique_ptr<Gdiplus::Bitmap> as_argb_bitmap(Gdiplus::Image* picture) {
  if (picture == nullptr) {
    return nullptr;
  }
  const INT width = static_cast<INT>(picture->GetWidth());
  const INT height = static_cast<INT>(picture->GetHeight());
  if (width <= 0 || height <= 0) {
    return nullptr;
  }
  std::unique_ptr<Gdiplus::Bitmap> copy =
      std::make_unique<Gdiplus::Bitmap>(width, height, PixelFormat32bppARGB);
  if (copy->GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  Gdiplus::Graphics graphics(copy.get());
  if (graphics.GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  graphics.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
  if (graphics.DrawImage(picture, 0, 0, width, height) != Gdiplus::Ok) {
    return nullptr;
  }
  return copy;
}

}  // namespace

GdiPlusImages::GdiPlusImages(std::size_t budget_bytes) : budget_bytes_(budget_bytes) {}

Gdiplus::Image* GdiPlusImages::get(std::string_view resource_id,
                                   std::span<const std::byte> encoded,
                                   bool white_is_transparent, std::string_view mask_id,
                                   std::span<const std::byte> mask_encoded) {
  const std::string key = cache_key(resource_id, white_is_transparent, mask_id);
  const std::unordered_map<std::string, Entry>::iterator found = entries_.find(key);
  if (found != entries_.end()) {
    // A hit is the whole point of the cache: the file is not looked at, and the entry becomes the
    // newest so the next eviction takes something else.
    lru_.splice(lru_.begin(), lru_, found->second.order);
    return found->second.image.get();
  }

  // Nothing to decode: the layout pass could not read the file the document names, and the page
  // draws around the hole. It is not cached, because a later load may ship the file.
  if (encoded.empty()) {
    return nullptr;
  }
  std::unique_ptr<Gdiplus::Image> image = decode(encoded, white_is_transparent, mask_encoded);
  if (!image) {
    return nullptr;
  }

  const std::size_t bytes = static_cast<std::size_t>(image->GetWidth()) *
                            static_cast<std::size_t>(image->GetHeight()) * 4u;
  Gdiplus::Image* const resident = image.get();
  lru_.push_front(key);
  entries_.emplace(lru_.front(), Entry{std::move(image), bytes, lru_.begin()});
  used_bytes_ += bytes;

  // The cap is soft. The picture just decoded is already held for the caller below, so it is never
  // the one evicted; only the older entries go, oldest first, until what is left fits.
  while (used_bytes_ > budget_bytes_ && entries_.size() > 1) {
    evict_oldest();
  }
  return resident;
}

void GdiPlusImages::clear() {
  entries_.clear();
  lru_.clear();
  used_bytes_ = 0;
}

void GdiPlusImages::evict_oldest() {
  const std::unordered_map<std::string, Entry>::iterator oldest = entries_.find(lru_.back());
  if (oldest == entries_.end()) {
    // A name the map no longer holds is bookkeeping, not an entry: drop it and say nothing was
    // evicted, so that the loop that called this still sees the list shrink instead of spinning on
    // the same stale name.
    lru_.pop_back();
    return;
  }
  used_bytes_ -= oldest->second.bytes;
  entries_.erase(oldest);
  lru_.pop_back();
}

std::unique_ptr<Gdiplus::Image> GdiPlusImages::decode(std::span<const std::byte> encoded,
                                                      bool white_is_transparent,
                                                      std::span<const std::byte> mask_encoded) const {
  if (encoded.empty() || encoded.size() > kMaxStreamBytes) {
    return nullptr;
  }

  // The encoded file is in memory already -- the layout pass read it out of the package -- so it is
  // decoded from a stream over those bytes and never from a file on disk. SHCreateMemStream makes
  // the stream at reference count one and that reference is the caller's, so it is attached rather
  // than handed to the ComPtr constructor, which would take one of its own and leave the stream --
  // and the copy of the encoded file it holds -- alive past this function. Owning the reference
  // here is what releases the stream at the end of the decode, after the read. Nothing asserts that
  // release: a stream outliving the decode is invisible to a pixel test, so the ownership verifies by
  // inspection. What the cache's own tests do cover is an entry's place in the eviction order --
  // gdiplus_image_cache_evicts_the_least_recently_used.
  ComPtr<IStream> stream;
  stream.Attach(::SHCreateMemStream(reinterpret_cast<const BYTE*>(encoded.data()),
                                    static_cast<UINT>(encoded.size())));
  if (!stream) {
    return nullptr;
  }
  // The picture is decoded while the Image is being made. Bytes that are no image at all -- or one
  // of a format GDI+ does not know -- leave a failed object rather than an exception.
  std::unique_ptr<Gdiplus::Image> image = std::make_unique<Gdiplus::Image>(stream.Get());
  if (image->GetLastStatus() != Gdiplus::Ok || image->GetWidth() == 0 ||
      image->GetHeight() == 0) {
    return nullptr;
  }
  // A picture with its own alpha already says which pixels are paper, and redrawing it to key its
  // white would round every edge: only a picture that carries no alpha -- a scan, an 8-bit bitmap,
  // a JPEG -- is keyed out. A mask is a cut-out rather than a keying, but it needs the pixels the
  // same way, so a masked picture is redrawn here too and both are applied to the one copy.
  const bool keyed = white_is_transparent && !Gdiplus::IsAlphaPixelFormat(image->GetPixelFormat());
  if (!keyed && mask_encoded.empty()) {
    return image;
  }

  std::unique_ptr<Gdiplus::Bitmap> keyed_bitmap = as_argb_bitmap(image.get());
  if (!keyed_bitmap) {
    return nullptr;
  }
  const UINT width = static_cast<UINT>(keyed_bitmap->GetWidth());
  const UINT height = static_cast<UINT>(keyed_bitmap->GetHeight());
  Gdiplus::Rect whole(0, 0, static_cast<INT>(width), static_cast<INT>(height));
  Gdiplus::BitmapData data{};
  if (keyed_bitmap->LockBits(&whole, Gdiplus::ImageLockModeRead | Gdiplus::ImageLockModeWrite,
                            PixelFormat32bppARGB, &data) != Gdiplus::Ok) {
    return nullptr;
  }
  if (keyed) {
    for (UINT row = 0; row < height; ++row) {
      auto* const pixels =
          reinterpret_cast<BYTE*>(static_cast<BYTE*>(data.Scan0) + row * data.Stride);
      for (UINT column = 0; column < width; ++column) {
        BYTE* const pixel = pixels + column * 4u;
        if (pixel[0] >= kPaperThreshold && pixel[1] >= kPaperThreshold &&
            pixel[2] >= kPaperThreshold) {
          *reinterpret_cast<DWORD*>(pixel) = 0u;
        }
      }
    }
  }
  // The mask is decoded the same way the picture was, into a bitmap whose pixels can be read, and
  // cuts the picture down in place. A mask that cannot be read leaves the picture whole.
  if (!mask_encoded.empty()) {
    std::unique_ptr<Gdiplus::Image> mask = decode(mask_encoded, false, {});
    if (const std::unique_ptr<Gdiplus::Bitmap> mask_pixels = as_argb_bitmap(mask.get())) {
      Gdiplus::Rect mask_rect(0, 0, mask_pixels->GetWidth(), mask_pixels->GetHeight());
      Gdiplus::BitmapData mask_data{};
      if (mask_pixels->LockBits(&mask_rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB,
                                &mask_data) == Gdiplus::Ok) {
        const PixelView picture_view{static_cast<std::uint8_t*>(data.Scan0),
                                     static_cast<int>(width), static_cast<int>(height),
                                     static_cast<std::ptrdiff_t>(data.Stride)};
        const MaskView mask_view{static_cast<const std::uint8_t*>(mask_data.Scan0),
                                 static_cast<int>(mask_rect.Width),
                                 static_cast<int>(mask_rect.Height),
                                 static_cast<std::ptrdiff_t>(mask_data.Stride)};
        static_cast<void>(apply_binary_mask(picture_view, mask_view));
        mask_pixels->UnlockBits(&mask_data);
      }
    }
  }
  keyed_bitmap->UnlockBits(&data);

  return keyed_bitmap;
}

}  // namespace ofd::render
