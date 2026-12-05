#include "render/d2d_backend.hpp"

#include "render/d2d_factory.hpp"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <utility>

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

// What a window without a usable DPI is measured at, and the DPI the device context works in:
// the control scales DPI itself -- every page is asked for at zoom times dpi / 96 -- so a target
// built from the context has one DIP to the pixel, whatever the monitor says.
constexpr unsigned kBaseDpi = 96;

[[noreturn]] void throw_hresult(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  throw RenderError(std::string(what) + " failed (HRESULT " + code + ')');
}

void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    throw_hresult(what, hr);
  }
}

// A backend status is an HRESULT for this backend; the interface only promises the backend's own
// code, so it is widened and narrowed here rather than spelled out at every return.
std::int32_t status_of(HRESULT hr) noexcept { return static_cast<std::int32_t>(hr); }

// The status paint() hands the caller: 0 for a frame that painted, and the failing HRESULT itself
// otherwise, which is what lost() reads. Present() and EndDraw() both have positive success codes
// -- DXGI_STATUS_OCCLUDED, a draw that ended with a status to report -- and those are frames that
// painted, not failures the caller should report and retry.
std::int32_t frame_status(HRESULT hr) noexcept {
  return SUCCEEDED(hr) ? 0 : static_cast<std::int32_t>(hr);
}

// The frame carries 0xAARRGGBB -- alpha in the top byte, then red, green and blue -- and
// Direct2D wants the four components separately.
D2D1_COLOR_F color_from_word(std::uint32_t word) noexcept {
  return D2D1_COLOR_F{static_cast<float>((word >> 16) & 0xFFu) / 255.0f,
                      static_cast<float>((word >> 8) & 0xFFu) / 255.0f,
                      static_cast<float>(word & 0xFFu) / 255.0f,
                      static_cast<float>((word >> 24) & 0xFFu) / 255.0f};
}

// A canvas smaller than one pixel still needs a pixel, and the pixel count is what a target
// bitmap has to be.
int canvas_pixels(float dip, float scale) noexcept {
  const int pixels = static_cast<int>(std::lround(dip * scale));
  return pixels > 0 ? pixels : 1;
}

// The context works in pixels at 96 DPI whatever the monitor is: the control scales DPI itself --
// every page is asked for at zoom times dpi / 96 -- so one DIP on a target built from the context
// is one pixel. Every device the backend holds goes through this, however it was made, so a
// create(), an attach() and a recovery all hand out the same context configuration.
void configure_context(D2dDevice& device) {
  device.context()->SetDpi(static_cast<float>(kBaseDpi), static_cast<float>(kBaseDpi));
}

D2D1_BITMAP_PROPERTIES1 pixel_properties(D2D1_BITMAP_OPTIONS options,
                                         D2D1_ALPHA_MODE alpha_mode) noexcept {
  return D2D1::BitmapProperties1(
      options, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, alpha_mode), 96.0f, 96.0f);
}

}  // namespace

// Transitional: the render target has to be made by the same factory the geometries were, so
// until Task 5c removes the device this answers the device's own factory.
ID2D1Factory* D2dBackend::device_factory() const noexcept {
  return device_ != nullptr ? device_->factory() : nullptr;
}

D2dBackend::D2dBackend(std::unique_ptr<D2dDevice> device) : device_(std::move(device)) {
  if (device_ != nullptr) {
    configure_context(*device_);
  }
  // The factories are made once and kept: a rebuild throws away the device and everything built
  // on it, and nothing a caller can see was made from these.
  factory_ = std::make_unique<D2dFactory>(D2dFactory::create());
  create_render_objects();
}

BackendKind D2dBackend::kind() const noexcept { return BackendKind::Direct2D; }

float D2dBackend::dpi_scale() const noexcept {
  return static_cast<float>(dpi_) / static_cast<float>(kBaseDpi);
}

void D2dBackend::create_device_objects() {
  // Whatever is standing goes first, the surface included: the chain was made from the device that
  // is going, so "a device without a chain" is the state this starts from and the only one it
  // leaves behind if it fails, whichever path brought it here.
  release_swap_chain();
  release_device_objects();
  auto created = std::make_unique<D2dDevice>(D2dDevice::create());
  configure_context(*created);
  device_ = std::move(created);
  create_render_objects();
}

void D2dBackend::create_render_objects() {
  // Reverse order of construction: the renderer borrows the two below it.
  renderer_.reset();
  images_.reset();
  fonts_.reset();
  if (!device_) {
    return;
  }
  if (rebuild_fails_for_testing_) {
    // The device was made and the font provider -- the first thing built on it -- could not be,
    // which is the shape of every real rebuild failure, from DirectWrite running out of memory to
    // a font collection that cannot be read. See set_rebuild_failure_for_testing.
    throw RenderError("the font provider could not be created");
  }
  fonts_ = std::make_unique<FontProvider>();
  images_ = std::make_unique<ImageCache>(*factory_);
  // Transitional: the context is still made by the device's own factory, and a geometry is
  // only usable by render targets of the factory that made it. Task 5c drops the device and
  // this becomes *factory_->factory().
  renderer_ = std::make_unique<D2dRenderer>(*device_->factory(), fonts_.get(), images_.get());
}

void D2dBackend::release_device_objects() noexcept {
  renderer_.reset();
  images_.reset();
  fonts_.reset();
  device_.reset();
}

void D2dBackend::release_swap_chain() noexcept {
  swap_chain_.Reset();
  buffer_width_ = 0;
  buffer_height_ = 0;
}

HRESULT D2dBackend::make_swap_chain(int width_px, int height_px) noexcept {
  // The factory behind the device's adapter: CreateSwapChainForHwnd is an IDXGIFactory2 call, and
  // the swap chain has to be made from this DXGI device, or no target built from its back buffer
  // would share the resource domain of the image cache.
  ComPtr<IDXGIAdapter> adapter;
  HRESULT hr = device_->dxgi_device()->GetAdapter(adapter.GetAddressOf());
  if (FAILED(hr)) {
    return hr;
  }
  ComPtr<IDXGIFactory2> factory;
  hr = adapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf()));
  if (FAILED(hr)) {
    return hr;
  }

  DXGI_SWAP_CHAIN_DESC1 description{};
  description.Width = static_cast<UINT>(width_px);
  description.Height = static_cast<UINT>(height_px);
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.Stereo = FALSE;
  description.SampleDesc.Count = 1;
  description.SampleDesc.Quality = 0;
  description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  description.BufferCount = 2;
  description.Scaling = DXGI_SCALING_STRETCH;
  // A flip model, and no alpha with the desktop: the Direct2D target built from the back buffer
  // is then a plain B8G8R8A8 surface, the same one the cached image bitmaps live in.
  description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
  description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  description.Flags = 0;

  ComPtr<IDXGISwapChain1> created;
  hr = factory->CreateSwapChainForHwnd(device_->d3d_device(), hwnd_, &description, nullptr,
                                      nullptr, created.GetAddressOf());
  if (FAILED(hr)) {
    return hr;
  }
  swap_chain_ = std::move(created);
  buffer_width_ = width_px;
  buffer_height_ = height_px;
  return S_OK;
}

bool D2dBackend::attach(HWND hwnd, int width_px, int height_px, unsigned dpi) {
  if (hwnd == nullptr) {
    return false;
  }
  hwnd_ = hwnd;
  width_ = width_px > 0 ? width_px : 0;
  height_ = height_px > 0 ? height_px : 0;
  dpi_ = dpi != 0 ? dpi : kBaseDpi;
  release_swap_chain();
  if (!device_) {
    try {
      create_device_objects();
    } catch (const std::exception&) {
      return false;
    }
  }
  if (width_ <= 0 || height_ <= 0) {
    // Nothing to present to yet: an empty client area leaves the surface to the first resize.
    return true;
  }
  return SUCCEEDED(make_swap_chain(width_, height_));
}

void D2dBackend::detach() noexcept {
  hwnd_ = nullptr;
  width_ = 0;
  height_ = 0;
  release_swap_chain();
  release_device_objects();
}

bool D2dBackend::resize(int width_px, int height_px, unsigned dpi) {
  width_ = width_px > 0 ? width_px : 0;
  height_ = height_px > 0 ? height_px : 0;
  dpi_ = dpi != 0 ? dpi : kBaseDpi;
  if (!swap_chain_ || width_ <= 0 || height_ <= 0) {
    // Nothing to resize: the first paint after a size comes back makes a surface of that size.
    return true;
  }
  if (width_ == buffer_width_ && height_ == buffer_height_) {
    return true;
  }
  // A flip-model chain allows nothing to hold the back buffer across this call; the frame's
  // target is released before Present(), so there is never one outstanding here.
  const HRESULT hr = swap_chain_->ResizeBuffers(0, static_cast<UINT>(width_),
                                               static_cast<UINT>(height_), DXGI_FORMAT_UNKNOWN, 0);
  if (FAILED(hr)) {
    // A device that has left takes its buffers with it, and a lost device is not a resize failure:
    // the next paint reports the loss and the caller recovers, which is the one place it is
    // handled. Any other failure leaves the buffers at the old size, and it is the next resize --
    // a size or a DPI change, not the next paint -- that tries again.
    if (lost(status_of(hr))) {
      return true;
    }
    return false;
  }
  buffer_width_ = width_;
  buffer_height_ = height_;
  return true;
}

std::int32_t D2dBackend::paint(const Frame& frame) {
  if (hwnd_ == nullptr || width_ <= 0 || height_ <= 0) {
    // Nothing to paint to: a control whose window is gone, or whose client area is empty, has no
    // frame to present and says so the way a frame with nothing on it does.
    return 0;
  }
  if (!device_ || renderer_ == nullptr) {
    // No device, or a device with nothing built on it: either way there is nothing to draw the
    // pages with, so the frame builds what is missing. A build that fails is a failed frame, never
    // a blank one presented as success -- that would leave the window white for every frame after.
    try {
      create_device_objects();
    } catch (const std::exception&) {
      return frame_status(E_FAIL);
    }
  }
  if (!swap_chain_) {
    const HRESULT hr = make_swap_chain(width_, height_);
    if (FAILED(hr)) {
      return frame_status(hr);
    }
  }

  ID2D1DeviceContext* const context = device_->context();
  // The pictures are cached per target: this frame draws with the ones the context made, and an
  // export that ran since the last frame left none behind.
  if (images_ != nullptr) {
    images_->set_target(context);
  }
  // One frame: take the current back buffer, bind it as the target, draw, and let both go again
  // before Present(). A flip-model chain must not be presenting while anything still holds the
  // buffer, which is why the target is a local and not a member kept between frames.
  ComPtr<IDXGISurface> surface;
  HRESULT hr = swap_chain_->GetBuffer(0, IID_PPV_ARGS(surface.GetAddressOf()));
  if (FAILED(hr)) {
    return frame_status(hr);
  }
  ComPtr<ID2D1Bitmap1> target;
  const D2D1_BITMAP_PROPERTIES1 properties =
      pixel_properties(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                       D2D1_ALPHA_MODE_IGNORE);
  hr = context->CreateBitmapFromDxgiSurface(surface.Get(), &properties, target.GetAddressOf());
  if (FAILED(hr)) {
    return frame_status(hr);
  }

  context->SetTarget(target.Get());
  context->BeginDraw();
  context->Clear(color_from_word(frame.background_bgra));

  HRESULT drawn = S_OK;
  try {
    if (renderer_ != nullptr) {
      const float dpi_factor = dpi_scale();
      for (const PagePlacement& page : frame.pages) {
        if (page.list == nullptr) {
          continue;
        }
        // The page's place in the document travels as the target's transform, and the renderer
        // composes its own DIP-to-pixel scale with it, so the page is drawn scaled at that
        // offset.
        context->SetTransform(D2D1::Matrix3x2F::Translation(page.x_dip, page.y_dip));
        renderer_->draw(*page.list, context, page.scale * dpi_factor);
      }
      context->SetTransform(D2D1::Matrix3x2F::Identity());
    }
  } catch (const std::exception&) {
    // The renderer leaves a target it failed on half drawn, so the frame ends here. EndDraw below
    // reports the device behind it, which is what the caller checks for.
    drawn = E_FAIL;
  }

  const HRESULT ended = context->EndDraw();
  context->SetTarget(nullptr);
  target.Reset();
  surface.Reset();
  if (FAILED(ended)) {
    return frame_status(ended);
  }
  if (FAILED(drawn)) {
    return frame_status(drawn);
  }
  return frame_status(swap_chain_->Present(1, 0));
}

bool D2dBackend::lost(std::int32_t status) const noexcept {
  // The three ways a disappearing device reaches Direct2D: the target has to be recreated, or the
  // whole device was removed or reset.
  return status == status_of(D2DERR_RECREATE_TARGET) ||
         status == status_of(DXGI_ERROR_DEVICE_REMOVED) ||
         status == status_of(DXGI_ERROR_DEVICE_RESET);
}

void D2dBackend::recover() {
  // The swap chain was made from the device that just left; it cannot outlive it.
  release_swap_chain();
  try {
    create_device_objects();
  } catch (const std::exception&) {
    // Nothing here can report it: the backend holds no device, and the next paint says so with a
    // failure of its own, which is the path the caller already reports. A device with nothing
    // built on it is not a state paint() could tell from a working one, so the half-built objects
    // go too: no device is the only thing a failed recovery may leave behind.
    release_device_objects();
    return;
  }
  if (hwnd_ != nullptr && width_ > 0 && height_ > 0) {
    static_cast<void>(make_swap_chain(width_, height_));
  }
}

void D2dBackend::reset_document() {
  if (!device_) {
    return;
  }
  create_render_objects();
}

bool D2dBackend::render_page(const ofd::DisplayList& list, float scale, unsigned dpi, Bitmap* out,
                             std::string* error) {
  // Direct2D takes the pixel size straight from `scale`: the target works at 96 DPI, so `dpi` --
  // what the caller measured that scale at, which a backend rasterising in DIP would need to be
  // told -- is already folded into it.
  static_cast<void>(dpi);
  if (error != nullptr) {
    error->clear();
  }
  if (out == nullptr) {
    if (error != nullptr) {
      *error = "render_page: no bitmap to fill";
    }
    return false;
  }
  *out = Bitmap{};
  if (!(scale > 0.0f) || !std::isfinite(scale)) {
    if (error != nullptr) {
      *error = "render_page: scale must be positive and finite";
    }
    return false;
  }
  if (!factory_ || renderer_ == nullptr) {
    if (error != nullptr) {
      *error = "render_page: there is no graphics device";
    }
    return false;
  }

  // The pictures are cached per target, and this target is about to go away: whatever it had
  // made is dropped on the way out, so the window's own bitmaps are made again rather than
  // handed over as somebody else's.
  struct ClearTarget {
    explicit ClearTarget(ImageCache* cache) noexcept : images(cache) {}
    ClearTarget(const ClearTarget&) = delete;
    ClearTarget& operator=(const ClearTarget&) = delete;
    ~ClearTarget() {
      if (images != nullptr) {
        images->clear_target();
      }
    }
    ImageCache* images;
  } clear_images(images_.get());

  try {
    const int width = canvas_pixels(list.width_dip, scale);
    const int height = canvas_pixels(list.height_dip, scale);

    // The page is rasterised into a WIC bitmap: software rendering, no graphics device, and the
    // pixels are readable by the CPU without a second copy through a staging bitmap.
    ComPtr<IWICBitmap> pixels;
    check(factory_->wic()->CreateBitmap(static_cast<UINT>(width), static_cast<UINT>(height),
                                       GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                                       pixels.GetAddressOf()),
          "IWICImagingFactory::CreateBitmap");

    const D2D1_PIXEL_FORMAT pixel_format =
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    const D2D1_RENDER_TARGET_PROPERTIES properties =
        D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, pixel_format,
                                     static_cast<float>(kBaseDpi), static_cast<float>(kBaseDpi),
                                     D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
    ComPtr<ID2D1RenderTarget> target;
    check(device_factory()->CreateWicBitmapRenderTarget(pixels.Get(), properties,
                                                       target.GetAddressOf()),
          "ID2D1Factory::CreateWicBitmapRenderTarget");

    if (images_ != nullptr) {
      images_->set_target(target.Get());
    }
    target->BeginDraw();
    target->Clear(color_from_word(0xFFFFFFFFu));
    renderer_->draw(list, target.Get(), scale);
    check(target->EndDraw(), "ID2D1RenderTarget::EndDraw");
    if (images_ != nullptr) {
      images_->clear_target();
    }

    const WICRect whole{0, 0, width, height};
    ComPtr<IWICBitmapLock> lock;
    check(pixels->Lock(&whole, WICBitmapLockRead, lock.GetAddressOf()), "IWICBitmap::Lock");
    UINT stride = 0;
    UINT available = 0;
    BYTE* data = nullptr;
    check(lock->GetStride(&stride), "IWICBitmapLock::GetStride");
    check(lock->GetDataPointer(&available, &data), "IWICBitmapLock::GetDataPointer");
    // The bitmap's stride need not be the tightly packed row the export hands its caller, so the
    // rows are copied one at a time.
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 4;
    if (data == nullptr || stride < row_bytes) {
      throw RenderError("the locked bitmap has a stride smaller than its width");
    }
    out->pixels.resize(row_bytes * static_cast<std::size_t>(height));
    for (int row = 0; row < height; ++row) {
      std::memcpy(out->pixels.data() + static_cast<std::size_t>(row) * row_bytes,
                  data + static_cast<std::size_t>(row) * stride, row_bytes);
    }

    out->width = width;
    out->height = height;
    out->stride = static_cast<int>(row_bytes);
    return true;
  } catch (const std::exception& failure) {
    *out = Bitmap{};
    if (error != nullptr) {
      *error = failure.what();
    }
    return false;
  }
}

}  // namespace ofd::render
