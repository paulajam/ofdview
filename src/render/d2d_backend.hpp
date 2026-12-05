#pragma once

// The Direct2D backend: a Direct3D device under a Direct2D context, a DXGI flip-model swap
// chain presenting to the window, and the font provider and image cache every page drawn on
// that device needs. All of it is device-bound, so a device that leaves is answered by
// throwing the lot away and building it again.
//
// The four types below this one stay public: the Direct2D-specific tests drive the renderer,
// the font provider and the image cache directly.

#include <cstdint>
#include <memory>
#include <string>

#include <d2d1_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include "ofd/display_list.hpp"
#include "render/backend.hpp"
#include "render/d2d_device.hpp"
#include "render/d2d_factory.hpp"
#include "render/d2d_renderer.hpp"
#include "render/font_provider.hpp"
#include "render/image_cache.hpp"

namespace ofd::render {

class D2dBackend final : public Backend {
 public:
  // `device` is the device the context, the fonts and the images are all built from, and it is
  // the backend's from here on. Its context is put on the 96 DPI every path through the backend
  // paints at on the way in, so a backend straight from here is configured like one that has
  // been attached, or recovered onto a new device.
  explicit D2dBackend(std::unique_ptr<D2dDevice> device);

  BackendKind kind() const noexcept override;

  bool attach(HWND hwnd, int width_px, int height_px, unsigned dpi) override;
  void detach() noexcept override;
  bool resize(int width_px, int height_px, unsigned dpi) override;

  std::int32_t paint(const Frame& frame) override;
  bool lost(std::int32_t status) const noexcept override;
  void recover() override;

  void reset_document() override;

  bool render_page(const ofd::DisplayList& list, float scale, unsigned dpi, Bitmap* out,
                   std::string* error) override;

  // Test seam: while this is set, building what sits on the device -- the font provider, the
  // image cache, the renderer -- throws, which is what a rebuild failing part-way looks like: the
  // device made and nothing built on it. It is what provokes the state a failed recover() leaves
  // behind, so a test can see what the paint after it reports. Read unsynchronised and set only
  // by a test: the control is single-threaded, like the window it paints, so the seam and its
  // reader are never on two threads at once.
  void set_rebuild_failure_for_testing(bool fail) noexcept { rebuild_fails_for_testing_ = fail; }

  // Test seams: what the backend holds right now, so a test can see that a window the host
  // destroyed, and the device reset a control recovers from, left the surface and the device the
  // way the control says they did. Read only by tests, and read by nothing in the backend.
  bool has_surface_for_testing() const noexcept { return swap_chain_ != nullptr; }
  D2dDevice* device_for_testing() const noexcept { return device_.get(); }

 private:
  // The context's DIP against the caller's DIP: what the control's pages, which are measured in
  // DIP, have to be scaled by to be drawn at the window's DPI.
  float dpi_scale() const noexcept;

  // The device and the render targets made from it, created together and thrown away together:
  // a target built from one device refuses the images cached on another. A build that fails part
  // way leaves a device with nothing built on it, which paint() repairs or reports, and which a
  // caller that has to give up answers with release_device_objects().
  void create_device_objects();
  void release_device_objects() noexcept;
  // Transitional: the Direct2D factory the current render target was made by, which is the one
  // the geometries have to come from too.
  ID2D1Factory* device_factory() const noexcept;

  // The font provider and the image cache, rebuilt on the current device. Both are document-
  // scoped as well, which is what reset_document() uses them for.
  void create_render_objects();

  // The window surface. `make_swap_chain` leaves the backend with no surface when it fails.
  HRESULT make_swap_chain(int width_px, int height_px) noexcept;
  void release_swap_chain() noexcept;

  // The Direct2D and WIC factories, made with the first device and kept across every rebuild:
  // they are device-independent, so nothing a rebuild throws away was made from them.
  std::unique_ptr<D2dFactory> factory_;
  // Declared device first, so everything built on it is destroyed before the device it belongs
  // to -- an image bitmap outliving its device is a leak of device memory.
  std::unique_ptr<D2dDevice> device_;
  std::unique_ptr<FontProvider> fonts_;
  std::unique_ptr<ImageCache> images_;
  std::unique_ptr<D2dRenderer> renderer_;
  // The swap chain's buffers are client-sized pixels, and a flip-model chain forbids anything
  // holding a back-buffer reference across Present(), so the target is made per frame and is not
  // kept here.
  Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain_;
  HWND hwnd_{nullptr};
  // The client area the caller last reported, and the size the buffers actually are -- they differ
  // only while a resize has failed, which is what makes the next one try again.
  int width_{0};
  int height_{0};
  int buffer_width_{0};
  int buffer_height_{0};
  unsigned dpi_{96};
  // The test seam above; false is the production behaviour.
  bool rebuild_fails_for_testing_{false};
};

}  // namespace ofd::render
