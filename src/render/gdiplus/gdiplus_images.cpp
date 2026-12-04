#include "render/gdiplus/gdiplus_images.hpp"

#include <string>
#include <utility>

#include <shlwapi.h>
#include <wrl/client.h>

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

// How near white a pixel has to be before a seal impression's paper is keyed out. A scanned paper
// is not exactly 255 after JPEG compression, and a colour the eye reads as paper is well above
// this; a stamp's own pale ink is below it.
constexpr BYTE kPaperThreshold = 245;

// The cache key: two decodes of the same file -- keyed and not -- are two different pictures, so
// they cannot share an entry.
std::string cache_key(std::string_view resource_id, bool white_is_transparent) {
  std::string key(resource_id);
  if (white_is_transparent) {
    key.push_back('\x01');
  }
  return key;
}

// SHCreateMemStream makes a read-only IStream over a block of memory and takes the length as a
// UINT. The bytes it points at are the display list's own, which outlive the whole of the decode.
constexpr std::size_t kMaxStreamBytes = 0xFFFFFFFFu;

}  // namespace

GdiPlusImages::GdiPlusImages(std::size_t budget_bytes) : budget_bytes_(budget_bytes) {}

Gdiplus::Image* GdiPlusImages::get(std::string_view resource_id,
                                   std::span<const std::byte> encoded,
                                   bool white_is_transparent) {
  const std::string key = cache_key(resource_id, white_is_transparent);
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
  std::unique_ptr<Gdiplus::Image> image = decode(encoded, white_is_transparent);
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
                                                      bool white_is_transparent) const {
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
  // a JPEG -- is keyed out.
  if (!white_is_transparent || Gdiplus::IsAlphaPixelFormat(image->GetPixelFormat())) {
    return image;
  }

  // Keying needs the pixels in one known layout, so the picture is redrawn into an ARGB bitmap of
  // its own size -- the decoded palette, 24-bit and premultiplied cases all come out the same --
  // and its paper is then made transparent. A picture that cannot be redrawn is dropped rather than
  // drawn with its paper: there is nothing to show it on.
  const UINT width = image->GetWidth();
  const UINT height = image->GetHeight();
  std::unique_ptr<Gdiplus::Bitmap> keyed = std::make_unique<Gdiplus::Bitmap>(
      static_cast<INT>(width), static_cast<INT>(height), PixelFormat32bppARGB);
  if (keyed->GetLastStatus() != Gdiplus::Ok) {
    return nullptr;
  }
  {
    Gdiplus::Graphics graphics(keyed.get());
    if (graphics.GetLastStatus() != Gdiplus::Ok) {
      return nullptr;
    }
    graphics.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
    if (graphics.DrawImage(image.get(), 0, 0, static_cast<INT>(width),
                           static_cast<INT>(height)) != Gdiplus::Ok) {
      return nullptr;
    }
  }
  Gdiplus::Rect whole(0, 0, static_cast<INT>(width), static_cast<INT>(height));
  Gdiplus::BitmapData data{};
  if (keyed->LockBits(&whole, Gdiplus::ImageLockModeRead | Gdiplus::ImageLockModeWrite,
                     PixelFormat32bppARGB, &data) != Gdiplus::Ok) {
    return nullptr;
  }
  for (UINT row = 0; row < height; ++row) {
    auto* const pixels = reinterpret_cast<BYTE*>(static_cast<BYTE*>(data.Scan0) + row * data.Stride);
    for (UINT column = 0; column < width; ++column) {
      BYTE* const pixel = pixels + column * 4u;
      if (pixel[0] >= kPaperThreshold && pixel[1] >= kPaperThreshold &&
          pixel[2] >= kPaperThreshold) {
        *reinterpret_cast<DWORD*>(pixel) = 0u;
      }
    }
  }
  keyed->UnlockBits(&data);

  return keyed;
}

}  // namespace ofd::render
