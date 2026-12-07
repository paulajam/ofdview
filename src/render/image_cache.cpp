#include "render/image_cache.hpp"

#include <cstdio>
#include <string>
#include <vector>

#include "render/d2d_factory.hpp"
#include "render/d2d_renderer.hpp"  // RenderError
#include "render/image_mask.hpp"

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

[[noreturn]] void throw_hresult(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  throw RenderError(std::string(what) + " failed (HRESULT " + code + ')');
}

// How near white a pixel has to be before a seal impression's paper is keyed out. A scanned paper
// is not exactly 255 after JPEG compression, and a colour the eye reads as paper is well above
// this; a stamp's own pale ink is below it.
constexpr unsigned kPaperThreshold = 245u;

// The cache key: two decodes of the same file -- keyed and not, cut out by one mask or another --
// are two different pictures, so they cannot share an entry. A mask is part of the key because the
// same picture under two masks is two pictures, and the cost is the picture's, not the mask's.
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

// Whether the picture stores transparency of its own. A file that does says which pixels are paper
// and must be drawn as stored -- redrawing it to key its white would round every edge -- so keying
// is only for the pictures that carry no alpha channel: a scan, an 8-bit bitmap, a JPEG.
bool picture_has_alpha(IWICImagingFactory* wic, IWICBitmapFrameDecode* frame) {
  WICPixelFormatGUID format{};
  if (FAILED(frame->GetPixelFormat(&format))) {
    return false;
  }
  ComPtr<IWICComponentInfo> info;
  if (FAILED(wic->CreateComponentInfo(format, info.GetAddressOf()))) {
    return false;
  }
  ComPtr<IWICPixelFormatInfo2> pixels;
  if (FAILED(info->QueryInterface(IID_PPV_ARGS(pixels.GetAddressOf())))) {
    return false;
  }
  BOOL transparent = FALSE;
  if (FAILED(pixels->SupportsTransparency(&transparent))) {
    return false;
  }
  return transparent != FALSE;
}

// The bitmap is made 96 DPI and premultiplied BGRA, matching the surfaces the page is
// drawn onto: one bitmap pixel is then one DIP, so the bitmap's own rectangle is its pixel
// size whatever DPI the file records, and scaling it onto the destination is the only
// mapping the renderer has to do.
D2D1_BITMAP_PROPERTIES bitmap_properties() {
  return D2D1::BitmapProperties(
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f,
      96.0f);
}

}  // namespace

ImageCache::ImageCache(D2dFactory& factory, std::size_t budget_bytes)
    : factory_(factory), budget_bytes_(budget_bytes) {}

void ImageCache::set_target(ID2D1RenderTarget* target) {
  if (target != current_target_) {
    drop_bitmaps();
    current_target_ = target;
  }
}

void ImageCache::clear_target() noexcept {
  drop_bitmaps();
  current_target_ = nullptr;
}

void ImageCache::clear() {
  entries_.clear();
  lru_.clear();
  used_bytes_ = 0;
  current_target_ = nullptr;
}

void ImageCache::drop_bitmaps() noexcept {
  // The pixels stay: they are the expensive part, and the next target draws from them.
  for (auto& [key, entry] : entries_) {
    entry.bitmap.Reset();
  }
}

ID2D1Bitmap* ImageCache::rasterise(Entry& entry) noexcept {
  if (current_target_ == nullptr || entry.pixels == nullptr) {
    return nullptr;
  }
  const D2D1_BITMAP_PROPERTIES properties = bitmap_properties();
  if (FAILED(current_target_->CreateBitmapFromWicBitmap(entry.pixels.Get(), &properties,
                                                       entry.bitmap.GetAddressOf()))) {
    return nullptr;
  }
  return entry.bitmap.Get();
}

ID2D1Bitmap* ImageCache::get(std::string_view resource_id, std::span<const std::byte> encoded,
                             bool white_is_transparent, std::string_view mask_id,
                             std::span<const std::byte> mask_encoded) {
  if (current_target_ == nullptr) {
    // Nothing is being drawn: a cache with no target has no domain to hand a bitmap to, and
    // says so rather than making one that could not be used.
    return nullptr;
  }
  const std::string key = cache_key(resource_id, white_is_transparent, mask_id);
  const std::unordered_map<std::string, Entry>::iterator found = entries_.find(key);
  if (found != entries_.end()) {
    // A hit is the whole point of the cache: the file is not looked at, and the entry
    // becomes the newest so the next eviction takes something else.
    lru_.splice(lru_.begin(), lru_, found->second.order);
    if (found->second.bitmap == nullptr) {
      return rasterise(found->second);
    }
    return found->second.bitmap.Get();
  }

  // Nothing to decode: the layout pass could not read the file the document names, and the
  // page draws around the hole. It is not cached, because a later load may ship the file.
  if (encoded.empty()) {
    return nullptr;
  }
  const ComPtr<IWICBitmap> pixels = decode(encoded, white_is_transparent, mask_encoded);
  if (pixels == nullptr) {
    return nullptr;
  }

  UINT width = 0;
  UINT height = 0;
  if (FAILED(pixels->GetSize(&width, &height))) {
    return nullptr;
  }
  const std::size_t bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
  lru_.push_front(key);
  Entry& entry = entries_[lru_.front()];
  entry.pixels = pixels;
  entry.bytes = bytes;
  entry.order = lru_.begin();
  used_bytes_ += bytes;

  // The cap is soft. The picture just decoded is already answered below, so it is never the one
  // evicted; only the older entries go, oldest first, until what is left fits.
  while (used_bytes_ > budget_bytes_ && entries_.size() > 1) {
    evict_oldest();
  }
  // The cache holds a reference too, so the bitmap stays valid after this frame returns.
  return rasterise(entries_.find(lru_.front())->second);
}

void ImageCache::evict_oldest() {
  const std::unordered_map<std::string, Entry>::iterator oldest = entries_.find(lru_.back());
  if (oldest == entries_.end()) {
    return;
  }
  used_bytes_ -= oldest->second.bytes;
  entries_.erase(oldest);
  lru_.pop_back();
}

ComPtr<IWICBitmap> ImageCache::decode(std::span<const std::byte> encoded,
                                      bool white_is_transparent,
                                      std::span<const std::byte> mask_encoded) {
  ComPtr<IWICBitmap> pixels;
  // IWICStream::InitializeFromMemory takes the length as a DWORD.
  constexpr std::size_t kMaxStreamBytes = 0xFFFFFFFFu;
  if (encoded.empty() || encoded.size() > kMaxStreamBytes) {
    return pixels;
  }

  IWICImagingFactory* const wic = factory_.wic();
  if (wic == nullptr) {
    return pixels;
  }

  // The encoded file is in memory already -- the layout pass read it out of the package --
  // so it is decoded from a WIC stream over those bytes and never from a file on disk.
  ComPtr<IWICStream> stream;
  if (FAILED(wic->CreateStream(stream.GetAddressOf()))) {
    return pixels;
  }
  // InitializeFromMemory asks for a writable pointer although a decoder only reads; the
  // bytes stay untouched for as long as the stream lives, which is the whole of this call.
  if (FAILED(stream->InitializeFromMemory(
          reinterpret_cast<BYTE*>(const_cast<std::byte*>(encoded.data())),
          static_cast<DWORD>(encoded.size())))) {
    return pixels;
  }

  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                          decoder.GetAddressOf()))) {
    return pixels;
  }
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, frame.GetAddressOf()))) {
    return pixels;
  }

  // Formats the decoder cannot present directly -- a CMYK JPEG, a palettised PNG, one with
  // straight alpha -- are converted once here, so the renderer only ever sees the layout
  // Direct2D draws fastest and blends correctly.
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(wic->CreateFormatConverter(converter.GetAddressOf()))) {
    return pixels;
  }
  if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom))) {
    return pixels;
  }

  UINT width = 0;
  UINT height = 0;
  if (FAILED(converter->GetSize(&width, &height)) || width == 0 || height == 0) {
    return pixels;
  }

  // The decoded pixels live in a WIC bitmap of their own, so they can be handed to any number
  // of render targets without decoding the file again.
  if (FAILED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                               pixels.GetAddressOf()))) {
    return pixels;
  }
  const WICRect whole{0, 0, static_cast<INT>(width), static_cast<INT>(height)};
  ComPtr<IWICBitmapLock> lock;
  if (FAILED(pixels->Lock(&whole, WICBitmapLockWrite, lock.GetAddressOf()))) {
    return ComPtr<IWICBitmap>{};
  }
  UINT stride = 0;
  BYTE* data = nullptr;
  UINT available = 0;
  if (FAILED(lock->GetStride(&stride))) {
    return ComPtr<IWICBitmap>{};
  }
  if (FAILED(lock->GetDataPointer(&available, &data))) {
    return ComPtr<IWICBitmap>{};
  }
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4u;
  if (data == nullptr || stride < row_bytes) {
    return ComPtr<IWICBitmap>{};
  }
  if (FAILED(converter->CopyPixels(&whole, stride, stride * height, data))) {
    return ComPtr<IWICBitmap>{};
  }

  // Keying needs the pixels, and they are in hand now: every pixel the eye would call white goes
  // to transparent black, which premultiplied BGRA makes one store per pixel whatever its colour
  // was.
  if (white_is_transparent && !picture_has_alpha(wic, frame.Get())) {
    for (UINT row = 0; row < height; ++row) {
      BYTE* const pixels_in_row = data + static_cast<std::size_t>(row) * stride;
      for (std::size_t at = 0; at + 4 <= row_bytes; at += 4) {
        BYTE* const pixel = pixels_in_row + at;
        const unsigned red = pixel[2];
        const unsigned green = pixel[1];
        const unsigned blue = pixel[0];
        if (red >= kPaperThreshold && green >= kPaperThreshold && blue >= kPaperThreshold) {
          pixel[0] = 0;
          pixel[1] = 0;
          pixel[2] = 0;
          pixel[3] = 0;
        }
      }
    }
  }
  // The mask cuts the picture down before anything draws it: the pixels are in hand, and the mask
  // is decoded the same way the picture was. A mask that cannot be read leaves the picture whole,
  // which is a picture that is too visible rather than one that is gone.
  if (!mask_encoded.empty()) {
    const ComPtr<IWICBitmap> mask = decode(mask_encoded, false, {});
    if (mask != nullptr) {
      PixelView picture_view{data, static_cast<int>(width), static_cast<int>(height),
                            static_cast<std::ptrdiff_t>(stride)};
      WICRect mask_rect{0, 0, 0, 0};
      UINT mask_width = 0;
      UINT mask_height = 0;
      if (SUCCEEDED(mask->GetSize(&mask_width, &mask_height)) && mask_width > 0 &&
          mask_height > 0) {
        mask_rect.Width = static_cast<INT>(mask_width);
        mask_rect.Height = static_cast<INT>(mask_height);
        ComPtr<IWICBitmapLock> mask_lock;
        if (SUCCEEDED(mask->Lock(&mask_rect, WICBitmapLockRead, mask_lock.GetAddressOf()))) {
          UINT mask_stride = 0;
          BYTE* mask_data = nullptr;
          UINT mask_available = 0;
          if (SUCCEEDED(mask_lock->GetStride(&mask_stride)) &&
              SUCCEEDED(mask_lock->GetDataPointer(&mask_available, &mask_data))) {
            const MaskView mask_view{mask_data, static_cast<int>(mask_width),
                                     static_cast<int>(mask_height),
                                     static_cast<std::ptrdiff_t>(mask_stride)};
            static_cast<void>(apply_binary_mask(picture_view, mask_view));
          }
        }
      }
    }
  }
  return pixels;
}

}  // namespace ofd::render
