#pragma once

// The Direct2D device the viewer draws with: one Direct3D 11 device (WARP when the machine
// has no usable GPU) and the Direct2D factory and device context built on top of it. The
// control creates one per window and every other renderer type borrows it, so the factory
// and the render targets it creates share a resource domain.

#include <d2d1_1.h>
#include <wrl/client.h>

namespace ofd::render {

class D2dDevice {
 public:
  // Creates the factory, the Direct3D device and the device context, falling back to WARP
  // when hardware creation fails. Throws RenderError (declared in d2d_renderer.hpp) when
  // even WARP cannot be created.
  static D2dDevice create();

  ID2D1Factory1* factory() const noexcept { return factory_.Get(); }
  ID2D1DeviceContext* context() const noexcept { return context_.Get(); }

  // Ends the draw session on context(), ignoring the result. Whoever draws into context()
  // owns BeginDraw/EndDraw (see D2dRenderer::draw); this exists so a device-lost failure
  // can be swallowed in a place that has no way to report it, such as window teardown.
  // Calling it when no session is open does nothing.
  void end_draw() noexcept;

 private:
  Microsoft::WRL::ComPtr<ID2D1Factory1> factory_;
  Microsoft::WRL::ComPtr<ID2D1Device> device_;
  Microsoft::WRL::ComPtr<ID2D1DeviceContext> context_;
};

}  // namespace ofd::render
