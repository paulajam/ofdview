#pragma once

// The Direct2D device the viewer draws with: one Direct3D 11 device (WARP when the machine
// has no usable GPU) and the Direct2D factory and device context built on top of it. The
// control creates one per window and every other renderer type borrows it, so the factory
// and the render targets it creates share a resource domain.

#include <d2d1_1.h>
#include <d3d11.h>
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

  // The two objects the context was built from, still owned here. Task 13 paints a window by
  // creating a DXGI swap-chain back buffer from dxgi_device() and handing it to a bitmap
  // target made on context(): both have to come from this device and no other, because
  // IDXGIFactory2::CreateSwapChainForHwnd refuses a swap chain built from a different DXGI
  // device, and a target on a different ID2D1Device is a different resource domain, which
  // would refuse every bitmap the ImageCache holds.
  ID2D1Device* device() const noexcept { return device_.Get(); }
  IDXGIDevice* dxgi_device() const noexcept { return dxgi_device_.Get(); }

  // The Direct3D 11 device behind dxgi_device(), which is what
  // IDXGIFactory2::CreateSwapChainForHwnd takes as its pDevice: it accepts the Direct3D
  // device itself, not the DXGI face queried off it.
  ID3D11Device* d3d_device() const noexcept { return d3d_device_.Get(); }

  // Ends the draw session on context(), ignoring the result. Whoever draws into context()
  // owns BeginDraw/EndDraw (see D2dRenderer::draw); this exists so a device-lost failure
  // can be swallowed in a place that has no way to report it, such as window teardown.
  // Calling it when no session is open does nothing.
  void end_draw() noexcept;

 private:
  Microsoft::WRL::ComPtr<ID2D1Factory1> factory_;
  Microsoft::WRL::ComPtr<ID2D1Device> device_;
  Microsoft::WRL::ComPtr<ID2D1DeviceContext> context_;
  // Declared before the DXGI face so it is released after it: the face is a QueryInterface of
  // this device and must not outlive it.
  Microsoft::WRL::ComPtr<ID3D11Device> d3d_device_;
  // The Direct3D device's DXGI face, which is what the Direct2D device was created from.
  // ID2D1Device does not hand it back -- only ID2D1Device2 does, behind a QueryInterface
  // and with a reference the caller would have to release -- so it is kept here, where the
  // caller never owns a reference.
  Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device_;
};

}  // namespace ofd::render
