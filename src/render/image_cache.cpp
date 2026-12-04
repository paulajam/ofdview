#include "render/image_cache.hpp"

#include <d2d1_1.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>
#include <string>
#include <vector>

#include "render/d2d_renderer.hpp"  // RenderError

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

// The cache key: two decodes of the same file -- keyed and not -- are two different bitmaps, so
// they cannot share an entry.
std::string cache_key(std::string_view resource_id, bool white_is_transparent) {
  std::string key(resource_id);
  if (white_is_transparent) {
    key.push_back('\x01');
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

ImageCache::ImageCache(D2dDevice& dev, std::size_t budget_bytes)
    : device_(dev), budget_bytes_(budget_bytes) {
  const HRESULT hr = ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(wic_.GetAddressOf()));
  if (FAILED(hr)) {
    throw_hresult("CoCreateInstance(CLSID_WICImagingFactory)", hr);
  }
}

ID2D1Bitmap* ImageCache::get(std::string_view resource_id, std::span<const std::byte> encoded,
                             bool white_is_transparent) {
  const std::string key = cache_key(resource_id, white_is_transparent);
  const std::unordered_map<std::string, Entry>::iterator found = entries_.find(key);
  if (found != entries_.end()) {
    // A hit is the whole point of the cache: the file is not looked at, and the entry
    // becomes the newest so the next eviction takes something else.
    lru_.splice(lru_.begin(), lru_, found->second.order);
    return found->second.bitmap.Get();
  }

  // Nothing to decode: the layout pass could not read the file the document names, and the
  // page draws around the hole. It is not cached, because a later load may ship the file.
  if (encoded.empty()) {
    return nullptr;
  }
  const ComPtr<ID2D1Bitmap> bitmap = decode(encoded, white_is_transparent);
  if (!bitmap) {
    return nullptr;
  }

  const D2D1_SIZE_U pixels = bitmap->GetPixelSize();
  const std::size_t bytes = static_cast<std::size_t>(pixels.width) *
                            static_cast<std::size_t>(pixels.height) * 4u;
  lru_.push_front(key);
  const Entry entry{bitmap, bytes, lru_.begin()};
  entries_.emplace(lru_.front(), entry);
  used_bytes_ += bytes;

  // The cap is soft. The bitmap just decoded is already returned below, so it is never the
  // one evicted; only the older entries go, oldest first, until what is left fits.
  while (used_bytes_ > budget_bytes_ && entries_.size() > 1) {
    evict_oldest();
  }
  // The cache holds a reference too, so the bitmap stays valid after this frame returns.
  return bitmap.Get();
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

ComPtr<ID2D1Bitmap> ImageCache::decode(std::span<const std::byte> encoded,
                                       bool white_is_transparent) {
  ComPtr<ID2D1Bitmap> bitmap;
  // IWICStream::InitializeFromMemory takes the length as a DWORD.
  constexpr std::size_t kMaxStreamBytes = 0xFFFFFFFFu;
  if (encoded.empty() || encoded.size() > kMaxStreamBytes) {
    return bitmap;
  }

  // The encoded file is in memory already -- the layout pass read it out of the package --
  // so it is decoded from a WIC stream over those bytes and never from a file on disk.
  ComPtr<IWICStream> stream;
  if (FAILED(wic_->CreateStream(stream.GetAddressOf()))) {
    return bitmap;
  }
  // InitializeFromMemory asks for a writable pointer although a decoder only reads; the
  // bytes stay untouched for as long as the stream lives, which is the whole of this call.
  if (FAILED(stream->InitializeFromMemory(
          reinterpret_cast<BYTE*>(const_cast<std::byte*>(encoded.data())),
          static_cast<DWORD>(encoded.size())))) {
    return bitmap;
  }

  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(wic_->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                           decoder.GetAddressOf()))) {
    return bitmap;
  }
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, frame.GetAddressOf()))) {
    return bitmap;
  }

  // Formats the decoder cannot present directly -- a CMYK JPEG, a palettised PNG, one with
  // straight alpha -- are converted once here, so the renderer only ever sees the layout
  // Direct2D draws fastest and blends correctly.
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(wic_->CreateFormatConverter(converter.GetAddressOf()))) {
    return bitmap;
  }
  if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom))) {
    return bitmap;
  }

  ID2D1DeviceContext* const context = device_.context();
  if (context == nullptr) {
    return bitmap;
  }
  const D2D1_BITMAP_PROPERTIES properties = bitmap_properties();
  if (!white_is_transparent || picture_has_alpha(wic_.Get(), frame.Get())) {
    if (FAILED(context->CreateBitmapFromWicBitmap(converter.Get(), &properties,
                                                  bitmap.GetAddressOf()))) {
      return bitmap;
    }
    return bitmap;
  }

  // Keying needs the pixels, so the picture is read back once and its paper -- every pixel the
  // eye would call white -- is zeroed. Premultiplied BGRA makes that one store per pixel: a
  // transparent black pixel is four zero bytes whatever its colour was.
  UINT width = 0;
  UINT height = 0;
  if (FAILED(converter->GetSize(&width, &height)) || width == 0 || height == 0) {
    return bitmap;
  }
  const UINT stride = width * 4u;
  std::vector<BYTE> pixels(static_cast<std::size_t>(stride) * height, 0);
  const WICRect whole{0, 0, static_cast<INT>(width), static_cast<INT>(height)};
  if (FAILED(converter->CopyPixels(&whole, stride, static_cast<UINT>(pixels.size()),
                                   pixels.data()))) {
    return bitmap;
  }
  for (std::size_t at = 0; at + 4 <= pixels.size(); at += 4) {
    const unsigned red = pixels[at + 2];
    const unsigned green = pixels[at + 1];
    const unsigned blue = pixels[at];
    if (red >= kPaperThreshold && green >= kPaperThreshold && blue >= kPaperThreshold) {
      pixels[at + 0] = 0;
      pixels[at + 1] = 0;
      pixels[at + 2] = 0;
      pixels[at + 3] = 0;
    }
  }
  if (FAILED(context->CreateBitmap(D2D1::SizeU(width, height), pixels.data(), stride, properties,
                                   bitmap.GetAddressOf()))) {
    return bitmap;
  }
  return bitmap;
}

}  // namespace ofd::render
