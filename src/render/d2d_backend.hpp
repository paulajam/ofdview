#pragma once

// The Direct2D backend: a window painted through an ID2D1HwndRenderTarget, a page exported
// through a WIC bitmap render target, and the font provider and image cache every page needs.
// No Direct3D device of its own: the Direct2D factory makes the window target, the exporter's
// target is software, and nothing this backend calls imports Direct3D.
//
// The four types below this one stay public: the Direct2D-specific tests drive the renderer,
// the font provider and the image cache directly.

#include <cstdint>
#include <memory>
#include <string>

#include <d2d1.h>
#include <wrl/client.h>

#include "ofd/display_list.hpp"
#include "render/backend.hpp"
#include "render/d2d_factory.hpp"
#include "render/d2d_renderer.hpp"
#include "render/font_provider.hpp"
#include "render/image_cache.hpp"

namespace ofd::render {

class D2dBackend final : public Backend {
 public:
  // Builds the factory and the objects every page needs -- the font provider, the image cache
  // and the renderer -- and throws RenderError when any of them cannot be made, which is what
  // create() reports as this backend being unavailable. Nothing here is window-bound, so a
  // backend straight from here exports pages, and attach() adds the window surface.
  D2dBackend();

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

  // Test seams, each the only way to see a failure a machine that works cannot produce.
  //
  // `set_rebuild_failure_for_testing` makes building the font provider throw, which is what a
  // rebuild failing part-way looks like: the factory made and nothing drawable built on it. It
  // is what reset_document() reports, and what turns create() into "the direct2d backend is not
  // available". `set_target_failure_for_testing` makes the next window surface fail to be made,
  // which is the one thing recover() can fail at. Both last until cleared, are read
  // unsynchronised, and are only ever set by a test: the control is single-threaded, like the
  // window it paints.
  void set_rebuild_failure_for_testing(bool fail) noexcept { rebuild_fails_for_testing_ = fail; }
  void set_target_failure_for_testing(bool fail) noexcept { target_fails_for_testing_ = fail; }

  // What the backend holds right now, so a test can see that a window the host destroyed, and the
  // rebuild a control recovers from, left the surface the way the control says they did.
  bool has_surface_for_testing() const noexcept { return target_ != nullptr; }
  ID2D1HwndRenderTarget* target_for_testing() const noexcept { return target_.Get(); }
  FontProvider* fonts_for_testing() const noexcept { return fonts_.get(); }

 private:
  // The target's DIP against the caller's DIP: what the control's pages, which are measured in
  // DIP, have to be scaled by to be drawn at the window's DPI.
  float dpi_scale() const noexcept;

  // The window surface. Made for the size and DPI last reported, and only when there is a client
  // area to fill: an empty one is not a failure, it is a control that has not been sized yet.
  // Returns false when the surface cannot be made, and leaves the backend with none.
  bool make_target() noexcept;
  void release_target() noexcept;

  // The font provider, the image cache and the renderer: what every page needs, built on the
  // factory and rebuilt when a document is closed. Throws RenderError when a part cannot be
  // made; a build that fails leaves nothing behind.
  void create_render_objects();
  void release_render_objects() noexcept;

  // Declared first, so everything made through it is destroyed before it.
  std::unique_ptr<D2dFactory> factory_;
  // Declared before the pictures and the renderer, so the pictures -- which belong to this
  // target -- are released before the target they were made on.
  Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> target_;
  std::unique_ptr<FontProvider> fonts_;
  std::unique_ptr<ImageCache> images_;
  std::unique_ptr<D2dRenderer> renderer_;
  HWND hwnd_{nullptr};
  // The client area the caller last reported, and the DPI the pages are scaled at. The target is
  // made at 96 DPI with one pixel per DIP, so the page scale carries the DPI and nothing is
  // scaled twice.
  int width_{0};
  int height_{0};
  unsigned dpi_{96};
  // The test seams above; false is the production behaviour.
  bool rebuild_fails_for_testing_{false};
  bool target_fails_for_testing_{false};
};

}  // namespace ofd::render
