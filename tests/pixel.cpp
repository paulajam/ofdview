#include "pixel.hpp"

#include <d2d1_1.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

#include "render/d2d_device.hpp"
#include "render/d2d_factory.hpp"
#include "render/d2d_renderer.hpp"
#include "render/font_provider.hpp"
#include "render/image_cache.hpp"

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
ofd::render::D2dDevice& harness_device() {
  static ofd::render::D2dDevice device = ofd::render::D2dDevice::create();
  return device;
}

// The cache a caller does not bring its own one to. It lives as long as the factory, so a
// page redrawn by one test does not evict another test's images.
ofd::render::ImageCache& shared_image_cache() {
  static ofd::render::ImageCache cache(render_factory());
  return cache;
}

// The bitmap covers the display list's canvas at `scale`, and a canvas smaller than one
// pixel still needs a pixel.
int canvas_pixels(float dip, float scale) {
  const int pixels = static_cast<int>(std::lround(dip * scale));
  return pixels > 0 ? pixels : 1;
}

// Copies `height` rows of `width` four-byte pixels out of a mapped target.
Bitmap copy_rows(const BYTE* data, UINT stride, int width, int height) {
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4;
  if (stride < row_bytes) {
    throw std::runtime_error("the mapped target has a stride smaller than its width");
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

D2D1_BITMAP_PROPERTIES1 pixel_properties(D2D1_BITMAP_OPTIONS options) {
  return D2D1::BitmapProperties1(options,
                                 D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                   D2D1_ALPHA_MODE_PREMULTIPLIED),
                                 96.0f, 96.0f);
}

}  // namespace

WicTarget make_wic_target(ofd::render::D2dFactory& factory, int width, int height) {
  WicTarget made;
  check(factory.wic()->CreateBitmap(static_cast<UINT>(width), static_cast<UINT>(height),
                                    GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                                    made.bitmap.GetAddressOf()),
        "IWICImagingFactory::CreateBitmap");
  const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_DEFAULT,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f,
      D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
  check(factory.factory()->CreateWicBitmapRenderTarget(made.bitmap.Get(), properties,
                                                       made.target.GetAddressOf()),
        "ID2D1Factory::CreateWicBitmapRenderTarget");
  return made;
}

ofd::render::D2dFactory& render_factory() {
  static ofd::render::D2dFactory factory = ofd::render::D2dFactory::create();
  return factory;
}

ofd::render::D2dDevice& render_device() { return harness_device(); }

const std::uint8_t* Bitmap::at(int x, int y) const {
  if (x < 0 || y < 0 || x >= w || y >= h) {
    return nullptr;
  }
  const std::size_t offset = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                              static_cast<std::size_t>(x)) * 4;
  return px.data() + offset;
}

Bitmap render_display_list(const ofd::DisplayList& list, float scale,
                           ofd::render::FontProvider* fonts,
                           ofd::render::ImageCache* images, float offset_y_dip) {
  ofd::render::D2dDevice& device = harness_device();
  ID2D1DeviceContext* const context = device.context();
  const int width = canvas_pixels(list.width_dip, scale);
  const int height = canvas_pixels(list.height_dip, scale);
  const D2D1_SIZE_U size = D2D1::SizeU(static_cast<UINT32>(width), static_cast<UINT32>(height));

  // A bitmap target on the device's own context is how the control paints, and it is the
  // only kind of target an image cached by ImageCache can be drawn on: a Direct2D bitmap
  // belongs to the resource domain of the device that made it.
  ComPtr<ID2D1Bitmap1> target_bitmap;
  check(context->CreateBitmap(size, nullptr, 0, pixel_properties(D2D1_BITMAP_OPTIONS_TARGET),
                             target_bitmap.GetAddressOf()),
        "ID2D1DeviceContext::CreateBitmap(target)");

  ComPtr<ID2D1Image> previous_target;
  context->GetTarget(previous_target.GetAddressOf());
  context->SetTarget(target_bitmap.Get());
  // 96 DPI keeps one DIP one pixel whatever the desktop's scaling is set to; anything else
  // would silently rescale the canvas.
  D2D1_POINT_2F previous_dpi{96.0f, 96.0f};
  context->GetDpi(&previous_dpi.x, &previous_dpi.y);
  context->SetDpi(96.0f, 96.0f);

  // The harness is the caller here, so it owns the draw session the renderer expects, and
  // it is also the caller whose transform the renderer has to compose with its own scale:
  // a page placed below another one is drawn by pre-translating the target.
  context->BeginDraw();
  context->Clear(D2D1::ColorF(D2D1::ColorF::White));
  context->SetTransform(D2D1::Matrix3x2F::Translation(0.0f, offset_y_dip));
  ofd::render::ImageCache& cache = images != nullptr ? *images : shared_image_cache();
  // The pictures the harness draws are cached for this target, not for whichever target drew
  // last: a Direct2D bitmap belongs to the target that made it.
  cache.set_target(context);
  ofd::render::D2dRenderer renderer(*device.factory(), fonts, &cache);
  renderer.draw(list, context, scale);
  check(context->EndDraw(), "ID2D1DeviceContext::EndDraw");
  context->SetTransform(D2D1::Matrix3x2F::Identity());
  cache.clear_target();

  context->SetDpi(previous_dpi.x, previous_dpi.y);
  context->SetTarget(previous_target.Get());

  // Reading the target back needs a copy into a bitmap the CPU may map.
  ComPtr<ID2D1Bitmap1> staging;
  check(context->CreateBitmap(size, nullptr, 0,
                             pixel_properties(D2D1_BITMAP_OPTIONS_CPU_READ |
                                              D2D1_BITMAP_OPTIONS_CANNOT_DRAW),
                             staging.GetAddressOf()),
        "ID2D1DeviceContext::CreateBitmap(staging)");
  check(staging->CopyFromBitmap(nullptr, target_bitmap.Get(), nullptr),
        "ID2D1Bitmap::CopyFromBitmap");

  D2D1_MAPPED_RECT mapped{};
  check(staging->Map(D2D1_MAP_OPTIONS_READ, &mapped), "ID2D1Bitmap::Map");
  const Bitmap result = copy_rows(mapped.bits, mapped.pitch, width, height);
  check(staging->Unmap(), "ID2D1Bitmap::Unmap");
  return result;
}

Bitmap render_page_with(ofd::render::BackendKind kind, const ofd::DisplayList& list, float scale) {
  std::string error;
  const std::unique_ptr<ofd::render::Backend> backend = ofd::render::create(kind, false, &error);
  if (backend == nullptr) {
    throw std::runtime_error(std::string("no ") + std::string(ofd::render::to_string(kind)) +
                             " backend to render with: " + error);
  }
  ofd::render::Bitmap rendered;
  if (!backend->render_page(list, scale, 96, &rendered, &error)) {
    throw std::runtime_error("rendering the page failed: " + error);
  }
  const std::size_t row_bytes = static_cast<std::size_t>(rendered.width) * 4;
  if (rendered.stride < 0 || static_cast<std::size_t>(rendered.stride) < row_bytes) {
    throw std::runtime_error("the rendered page has a stride smaller than its width");
  }
  Bitmap result;
  result.w = rendered.width;
  result.h = rendered.height;
  result.px.resize(row_bytes * static_cast<std::size_t>(rendered.height));
  for (int y = 0; y < rendered.height; ++y) {
    std::memcpy(result.px.data() + static_cast<std::size_t>(y) * row_bytes,
                rendered.pixels.data() + static_cast<std::size_t>(y) *
                                             static_cast<std::size_t>(rendered.stride),
                row_bytes);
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
