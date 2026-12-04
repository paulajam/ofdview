#include "render/gdiplus/gdiplus_images.hpp"

#include <string>
#include <utility>

#include <shlwapi.h>
#include <wrl/client.h>

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

// SHCreateMemStream makes a read-only IStream over a block of memory and takes the length as a
// UINT. The bytes it points at are the display list's own, which outlive the whole of the decode.
constexpr std::size_t kMaxStreamBytes = 0xFFFFFFFFu;

}  // namespace

GdiPlusImages::GdiPlusImages(std::size_t budget_bytes) : budget_bytes_(budget_bytes) {}

Gdiplus::Image* GdiPlusImages::get(std::string_view resource_id,
                                   std::span<const std::byte> encoded) {
  const std::unordered_map<std::string, Entry>::iterator found = entries_.find(
      std::string(resource_id));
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
  std::unique_ptr<Gdiplus::Image> image = decode(encoded);
  if (!image) {
    return nullptr;
  }

  const std::size_t bytes = static_cast<std::size_t>(image->GetWidth()) *
                            static_cast<std::size_t>(image->GetHeight()) * 4u;
  Gdiplus::Image* const resident = image.get();
  lru_.push_front(std::string(resource_id));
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

std::unique_ptr<Gdiplus::Image> GdiPlusImages::decode(std::span<const std::byte> encoded) const {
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
  return image;
}

}  // namespace ofd::render
