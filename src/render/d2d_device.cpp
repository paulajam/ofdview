#include "render/d2d_device.hpp"

#include <d3d11.h>
#include <dxgi.h>

#include <cstdio>
#include <iterator>
#include <string>

#include "render/d2d_renderer.hpp"  // RenderError

namespace ofd::render {
namespace {

using Microsoft::WRL::ComPtr;

[[noreturn]] void throw_hresult(const char* what, HRESULT hr) {
  char code[16];
  std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(hr));
  throw RenderError(std::string(what) + " failed (HRESULT " + code + ')');
}

// WIC and the imaging formats need COM, and neither the window nor the exporter
// initialises it on the renderer's behalf. Once per process is enough; a different
// apartment model already in place is not an error, because Direct2D works in either.
void initialise_com_once() {
  struct Once {
    Once() { ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE); }
  };
  static Once once;
}

ComPtr<ID3D11Device> create_d3d_device() {
  // Feature level 11_1 is deliberately absent: asking for it on a runtime older than
  // Windows 8 fails the whole call rather than falling back.
  static constexpr D3D_FEATURE_LEVEL kLevels[] = {
      D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
      D3D_FEATURE_LEVEL_9_1};
  static constexpr D3D_DRIVER_TYPE kDrivers[] = {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP};

  HRESULT failure = S_OK;
  for (const D3D_DRIVER_TYPE driver : kDrivers) {
    ComPtr<ID3D11Device> device;
    failure = ::D3D11CreateDevice(nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 kLevels, static_cast<UINT>(std::size(kLevels)),
                                 D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, nullptr);
    if (SUCCEEDED(failure)) {
      return device;
    }
  }
  throw_hresult("Direct3D device creation", failure);
}

}  // namespace

D2dDevice D2dDevice::create() {
  initialise_com_once();

  D2dDevice device;
  HRESULT hr = ::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                  nullptr,
                                  reinterpret_cast<void**>(device.factory_.GetAddressOf()));
  if (FAILED(hr)) {
    throw_hresult("Direct2D factory creation", hr);
  }

  const ComPtr<ID3D11Device> d3d = create_d3d_device();
  hr = d3d.As(&device.dxgi_device_);
  if (FAILED(hr)) {
    throw_hresult("ID3D11Device::QueryInterface(IDXGIDevice)", hr);
  }
  device.d3d_device_ = d3d;

  hr = device.factory_->CreateDevice(device.dxgi_device_.Get(), device.device_.GetAddressOf());
  if (FAILED(hr)) {
    throw_hresult("ID2D1Factory1::CreateDevice", hr);
  }

  hr = device.device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,
                                           device.context_.GetAddressOf());
  if (FAILED(hr)) {
    throw_hresult("ID2D1Device::CreateDeviceContext", hr);
  }

  return device;
}

void D2dDevice::end_draw() noexcept {
  if (context_) {
    static_cast<void>(context_->EndDraw());
  }
}

}  // namespace ofd::render
