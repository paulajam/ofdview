#include "pixel.hpp"

#include <d2d1_1.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

#include "render/d2d_device.hpp"
#include "render/d2d_renderer.hpp"
#include "render/font_provider.hpp"

namespace ofd::test {
namespace {

using Microsoft::WRL::ComPtr;

[[noreturn]] void throw_hresult(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  throw std::runtime_error(std::string(what) + " failed (HRESULT " + code + ')');
}

void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    throw_hresult(what, hr);
  }
}

// One device for the whole test run: creating a D3D11 device costs more than every test
// in this file put together, and the harness only ever draws with it.
ofd::render::D2dDevice& shared_device() {
  static ofd::render::D2dDevice device = ofd::render::D2dDevice::create();
  return device;
}

ComPtr<IWICImagingFactory> imaging_factory() {
  ComPtr<IWICImagingFactory> factory;
  check(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(factory.GetAddressOf())),
        "CoCreateInstance(CLSID_WICImagingFactory)");
  return factory;
}

// The bitmap covers the display list's canvas at `scale`, and a canvas smaller than one
// pixel still needs a pixel.
int canvas_pixels(float dip, float scale) {
  const int pixels = static_cast<int>(std::lround(dip * scale));
  return pixels > 0 ? pixels : 1;
}

}  // namespace

const std::uint8_t* Bitmap::at(int x, int y) const {
  if (x < 0 || y < 0 || x >= w || y >= h) {
    return nullptr;
  }
  const std::size_t offset = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                              static_cast<std::size_t>(x)) * 4;
  return px.data() + offset;
}

Bitmap render_display_list(const ofd::DisplayList& list, float scale,
                           ofd::render::FontProvider* fonts) {
  ofd::render::D2dDevice& device = shared_device();
  const int width = canvas_pixels(list.width_dip, scale);
  const int height = canvas_pixels(list.height_dip, scale);

  const ComPtr<IWICImagingFactory> wic = imaging_factory();
  ComPtr<IWICBitmap> bitmap;
  check(wic->CreateBitmap(static_cast<UINT>(width), static_cast<UINT>(height),
                          GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                          bitmap.GetAddressOf()),
        "IWICImagingFactory::CreateBitmap");

  // 96 DPI keeps one DIP one pixel whatever the desktop's scaling is set to; anything else
  // would silently rescale the canvas.
  const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_DEFAULT,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f,
      96.0f);
  ComPtr<ID2D1RenderTarget> target;
  check(device.factory()->CreateWicBitmapRenderTarget(bitmap.Get(), properties,
                                                      target.GetAddressOf()),
        "ID2D1Factory::CreateWicBitmapRenderTarget");

  // The harness is the caller here, so it owns the draw session the renderer expects.
  target->BeginDraw();
  target->Clear(D2D1::ColorF(D2D1::ColorF::White));
  ofd::render::D2dRenderer renderer(device, fonts);
  renderer.draw(list, target.Get(), scale);
  check(target->EndDraw(), "ID2D1RenderTarget::EndDraw");

  ComPtr<IWICBitmapLock> lock;
  const WICRect whole{0, 0, width, height};
  check(bitmap->Lock(&whole, WICBitmapLockRead, lock.GetAddressOf()), "IWICBitmap::Lock");
  UINT stride = 0;
  check(lock->GetStride(&stride), "IWICBitmapLock::GetStride");
  UINT buffer_size = 0;
  BYTE* data = nullptr;
  check(lock->GetDataPointer(&buffer_size, &data), "IWICBitmapLock::GetDataPointer");

  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4;
  if (stride < row_bytes || buffer_size < stride * static_cast<std::size_t>(height)) {
    throw std::runtime_error("IWICBitmapLock buffer is smaller than the canvas");
  }

  Bitmap result;
  result.w = width;
  result.h = height;
  result.px.resize(row_bytes * static_cast<std::size_t>(height));
  for (int y = 0; y < height; ++y) {
    std::memcpy(result.px.data() + static_cast<std::size_t>(y) * row_bytes,
                data + static_cast<std::size_t>(y) * stride, row_bytes);
  }
  return result;
}

int count_pixels_near(const Bitmap& b, std::uint8_t r, std::uint8_t g, std::uint8_t bl,
                      int tol) {
  int count = 0;
  for (int y = 0; y < b.h; ++y) {
    for (int x = 0; x < b.w; ++x) {
      const std::uint8_t* p = b.at(x, y);
      if (p == nullptr) {
        continue;
      }
      if (std::abs(static_cast<int>(p[2]) - static_cast<int>(r)) <= tol &&
          std::abs(static_cast<int>(p[1]) - static_cast<int>(g)) <= tol &&
          std::abs(static_cast<int>(p[0]) - static_cast<int>(bl)) <= tol) {
        ++count;
      }
    }
  }
  return count;
}

}  // namespace ofd::test
