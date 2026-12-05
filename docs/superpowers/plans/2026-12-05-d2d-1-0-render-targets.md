# Direct2D 1.0 渲染目标迁移：实现计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 把 D2D 后端从 1.1 设备上下文 + DXGI 交换链迁到 1.0 渲染目标，使两个 exe 的导入表不含 `d3d11.dll` / `dxgi.dll`，渲染语义与测试覆盖不变。

**Architecture:** `D2dDevice`（D3D11 设备 + `ID2D1DeviceContext`）被 `D2dFactory`（`ID2D1Factory` + `IWICImagingFactory` + COM 一次）取代；窗口表面由 `ID2D1HwndRenderTarget` 承担，`EndDraw` 即呈现；导出改为 `IWICBitmap` + `CreateWicBitmapRenderTarget` + `IWICBitmap::Lock`。`ImageCache` 解码成 `IWICBitmap` 并按"当前 target"（`set_target`）产出 `ID2D1Bitmap`；`FontProvider` 与 `D2dRenderer` 与设备解耦。

**Tech Stack:** C++20、MSVC v145、CMake 3.28、Direct2D 1.0、DirectWrite、WIC、GDI+（另一后端，不改）。

**Spec:** `docs/superpowers/specs/2026-12-05-d2d-1-0-render-targets-design.md`

## Global Constraints

- 目标平台：Windows 10 1809+，x64；`/W4 /WX /permissive- /utf-8`，警告即错误。
- `Backend` 接口（`attach/detach/resize/paint/lost/recover/reset_document/render_page`）、`src/view/**`、`src/api/**`、`demo/**`、GDI+ 后端一律不改。
- 目标 DPI 恒为 96：窗口 target 像素尺寸 = 客户区像素，1 DIP = 1 像素。
- 像素格式恒为 `DXGI_FORMAT_B8G8R8A8_UNORM`（枚举来自 `dxgiformats.h`，不需要链 `dxgi.lib`）；导出 alpha 模式 PREMULTIPLIED，窗口 IGNORE。
- CMake 里 `d3d11`、`dxgi` 必须从 `ofdview` 的链接列表消失；源码里不得出现 `d3d11.h` / `dxgi*.h` / `Indexing` 类 D3D 调用。
- 每个任务的验收：`cmake --build build --config Debug --parallel` 通过 + 双后端测试全绿（`ctest --test-dir build -C Debug --output-on-failure`）。
- 提交信息沿用仓库风格（`fix:` / `feat:` / `build:` 前缀，一句话说明"为什么"）。

## Review Focus

- **同一 `ImageCache` 被两个 target 交替使用**（窗口绘制 ↔ 导出）：期望两边都不报 `D2DERR_WRONG_RESOURCE_DOMAIN`，导出后第一帧仍正常出图 → Task 3 的 `image_cache_switches_target` + Task 5b/5c 的导出后再绘制用例。
- **`recover()` 之后立刻 `paint()`**：期望没有 target 也能自建并画出来，且字体不用重注册 → Task 5c 的 `backend_recover_keeps_the_fonts` / `backend_failed_recover_leaves_nothing_to_paint_on`。
- **无窗口导出**（`attach()` 从未调用）：期望 `render_page` 照常工作 → Task 5b 的 `backend_render_page_without_attach`（现有 `backend_render_page_matches_the_renderer` 已覆盖，保留）。
- **0×0 客户区 / 宿主先销毁窗口**：期望 `attach` 不算失败、`detach` 后 `paint` 返回 0 → Task 5c 的 `backend_attach_with_empty_client`（现有用例保留改写）。
- **被回收的 target 指针复用**：期望缓存不会把旧 bitmap 交给新 target → Task 3 的 `image_cache_switches_target`（`set_target` 同一指针值两次，第二次仍重建 bitmap）。

---

### Task 1: `D2dFactory`（取代 `D2dDevice` 的第一步，新旧并存）

**Files:**
- Create: `src/render/d2d_factory.hpp`, `src/render/d2d_factory.cpp`
- Test: `tests/test_render_path.cpp`（追加用例）
- Modify: `CMakeLists.txt`（`ofdview` 源文件列表加 `src/render/d2d_factory.cpp`）

**Interfaces:**
- Consumes: `ofd::render::RenderError`（`render/d2d_renderer.hpp`）。
- Produces:
  ```cpp
  namespace ofd::render {
  class D2dFactory {
   public:
    static D2dFactory create();                 // 失败抛 RenderError
    ID2D1Factory* factory() const noexcept;
    IWICImagingFactory* wic() const noexcept;
   private:
    Microsoft::WRL::ComPtr<ID2D1Factory> factory_;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic_;
  };
  }
  ```

- [ ] **Step 1: 写失败用例**（`tests/test_render_path.cpp`，紧邻现有 `render_device_creates`）

```cpp
TEST_REQUIRES_BACKEND(Direct2D, render_factory_creates) {
  ofd::render::D2dFactory first = ofd::render::D2dFactory::create();
  CHECK(first.factory() != nullptr);
  CHECK(first.wic() != nullptr);
  // 工厂是设备无关资源，建第二个不是错误。
  ofd::render::D2dFactory second = ofd::render::D2dFactory::create();
  CHECK(second.factory() != nullptr);
  CHECK(second.factory() != first.factory());
}
```

- [ ] **Step 2: 跑，确认失败**

Run: `cmake --build build --config Debug --parallel` → 编译失败：`D2dFactory` 未声明。

- [ ] **Step 3: 实现**

`d2d_factory.cpp`：文件内 `initialise_com_once()`（`CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)`，`static Once` 只跑一次）从 `d2d_device.cpp:30` 原样搬来；`create()` 里 `initialise_com_once()` → `D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, ...)` → `CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(...))`；失败抛 `RenderError("Direct2D factory creation failed (HRESULT 0x%08lX)")` / `"WIC imaging factory creation failed (HRESULT 0x...)"`（复用 `d2d_device.cpp` 的 `throw_hresult` 写法）。

- [ ] **Step 4: 跑，确认通过**

Run: `cmake --build build --config Debug --parallel && ./build/Debug/ofdview_tests.exe --filter render_factory`
Expected: `PASS`，末行 `N tests, 0 failures`。

- [ ] **Step 5: 提交**

```bash
git add src/render/d2d_factory.* tests/test_render_path.cpp CMakeLists.txt
git commit -m "feat: add a Direct2D factory with no Direct3D device behind it"
```

---

### Task 2: `FontProvider` 与设备解耦

**Files:**
- Modify: `src/render/font_provider.hpp:77-80`, `src/render/font_provider.cpp:472-478`
- Test: `tests/test_font_provider.cpp:88` 等 14 处 `FontProvider provider(shared_device());` → `FontProvider provider;`
- Modify: `src/render/d2d_backend.cpp`（构造处）、`tests/test_render_text.cpp:44,297`, `tests/pixel.cpp`, `tests/test_backend.cpp`

**Interfaces:**
- Produces: `explicit FontProvider();`（无参构造，失败抛 `RenderError`）。

- [ ] **Step 1: 写失败用例**（`tests/test_font_provider.cpp` 追加）

```cpp
TEST(font_provider_needs_no_graphics_device) {
  ofd::render::FontProvider provider;
  // 有系统字体集合就有可用的字体链，与 D2D 设备无关。
  CHECK_FALSE(provider.choose("Segoe UI", false, false).family.empty());
}
```

（导入/嵌入字体用例不动断言语义，只改构造。）

- [ ] **Step 2: 跑，确认失败**：编译失败，`FontProvider` 需要 `D2dDevice&`。

- [ ] **Step 3: 实现**：去掉参数与 `dev.factory() == nullptr` 的那条检查；`font_provider.hpp` 删掉 `#include "render/d2d_device.hpp"`；注释里"the device the runs are drawn on"改为"DirectWrite 资源与渲染目标无关，provider 只持有一个 `IDWriteFactory5`"。

- [ ] **Step 4: 跑，确认通过**：`./build/Debug/ofdview_tests.exe --filter font_` 全绿；再跑双后端 ctest 全绿。

- [ ] **Step 5: 提交**

```bash
git commit -am "feat: let the font provider stand without a graphics device"
```

---

### Task 3: `ImageCache` 解码成 `IWICBitmap`，按当前 target 产出 bitmap

**Files:**
- Modify: `src/render/image_cache.hpp` / `.cpp`（整体改写，约 223 → 约 240 行）
- Modify: `tests/pixel.hpp` / `tests/pixel.cpp`（新增 `make_wic_target` helper，供本任务与 Task 4/5a 用）
- Test: `tests/test_image_cache.cpp`（构造改写 + 新用例）、`tests/test_render_image.cpp:94,132,161`
- Modify: `src/render/d2d_backend.{hpp,cpp}`（加 `std::unique_ptr<D2dFactory> factory_`，`paint`/`render_page` 前 `set_target`）

**Interfaces:**
```cpp
class ImageCache {
 public:
  explicit ImageCache(D2dFactory& factory, std::size_t budget_bytes = 64u * 1024 * 1024);
  void set_target(ID2D1RenderTarget* target);     // 变了就丢所有 ID2D1Bitmap，保留解码缓存
  void clear_target() noexcept;                   // 丢 bitmap，保留解码缓存
  void clear();                                   // 解码缓存与 bitmap 都丢（reset_document 用）
  ID2D1Bitmap* get(std::string_view resource_id, std::span<const std::byte> encoded,
                   bool white_is_transparent = false);   // 签名不变；target 为空时返回 nullptr
  std::size_t used_bytes() const noexcept;
};

// tests/pixel.hpp
Microsoft::WRL::ComPtr<ID2D1RenderTarget> make_wic_target(D2dFactory& factory, int width,
                                                         int height);   // 白底、96 DPI、PBGRA
```
- Entry：`ComPtr<IWICBitmap> pixels`、`ComPtr<ID2D1Bitmap> bitmap`、`std::size_t bytes`、LRU 迭代器。

- [ ] **Step 1: 写失败用例**（`tests/test_image_cache.cpp`）

```cpp
TEST(image_cache_switches_target) {
  ofd::render::D2dFactory factory = ofd::render::D2dFactory::create();
  ofd::render::ImageCache cache(factory);
  const auto png = tiny_png_bytes();           // 文件里已有的测试图字节

  auto target_a = ofd::test::make_wic_target(factory, 64, 64);
  cache.set_target(target_a.Get());
  ID2D1Bitmap* first = cache.get("img", png);
  REQUIRE(first != nullptr);

  auto target_b = ofd::test::make_wic_target(factory, 64, 64);
  cache.set_target(target_b.Get());
  ID2D1Bitmap* second = cache.get("img", png);        // 编码字节可以为空：解码缓存命中
  REQUIRE(second != nullptr);
  CHECK(second != first);

  cache.set_target(target_a.Get());                    // 回到 A：旧 bitmap 已丢，必然是新对象
  ID2D1Bitmap* third = cache.get("img", {});
  REQUIRE(third != nullptr);
  CHECK(third != first);

  cache.set_target(nullptr);
  CHECK(cache.get("img", {}) == nullptr);
}
```

- [ ] **Step 2: 跑，确认失败**：`set_target` / 新构造未声明。

- [ ] **Step 3: 实现**
  - `decode()` → 返回 `ComPtr<IWICBitmap>`：`factory_->wic()->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &b)`；`b->Lock(whole, WICBitmapLockWrite, &lock)`，非 key 分支把 `converter->CopyPixels(...)` 直接写进 `lock->GetDataPointer()`（按 `lock->GetStride()` 逐行）；key 分支在锁内把近白像素清零。`picture_has_alpha` 逻辑不变。
  - `get()`：`current_target_ == nullptr` → nullptr；命中且有 `bitmap` → 返回；否则 `current_target_->CreateBitmapFromWicBitmap(pixels.Get(), &props, &bitmap)`（props = 96 DPI + PBGRA/PREMULTIPLIED，即今天的 `bitmap_properties()`）。
  - `set_target(t)`：`t != current_target_` → 遍历 entries 重置 `bitmap`；记下 `current_target_`。
  - 预算淘汰不因 `bitmap` 变化——仍按 `bytes` 计，`evict_oldest()` 照旧。
  - `d2d_backend`：构造加 `factory_ = std::make_unique<D2dFactory>(D2dFactory::create())`（`device_` 仍在，Task 5c 才删），`images_ = std::make_unique<ImageCache>(*factory_)`；`paint()` 在 `BeginDraw` 前 `images_->set_target(device_->context())`；`render_page()` 在 `SetTarget(target.Get())` 后 `images_->set_target(device_->context())`，`Restore` 析构时 `clear_target()`。本任务不引入行为变化。

- [ ] **Step 4: 跑，确认通过**：`--filter image_` 全绿；双后端 ctest 全绿。

- [ ] **Step 5: 提交**

```bash
git commit -am "feat: decode pictures once and hand each render target its own bitmap"
```

---

### Task 4: `D2dRenderer` 拿工厂而不是设备

**Files:**
- Modify: `src/render/d2d_renderer.hpp:38-41`, `src/render/d2d_renderer.cpp:511-528`
- Test: `tests/test_render_path.cpp` 等所有 `D2dRenderer renderer(device, ...)` → `renderer(*factory.factory(), ...)`

**Interfaces:**
- Produces: `explicit D2dRenderer(ID2D1Factory& factory, FontProvider* fonts = nullptr, ImageCache* images = nullptr);`（`draw` 签名不变）

- [ ] **Step 1: 写失败用例**（`tests/test_render_path.cpp` 追加）

```cpp
TEST_REQUIRES_BACKEND(Direct2D, render_draws_with_a_factory_alone) {
  ofd::render::D2dFactory factory = ofd::render::D2dFactory::create();
  ofd::render::D2dRenderer renderer(*factory.factory());
  DisplayList list = canvas();
  list.items.push_back(filled_rect(10, 10, 50, 50, kRed));
  auto target = ofd::test::make_wic_target(factory, 100, 100);   // Task 3 的 helper
  REQUIRE(target != nullptr);
  target->BeginDraw();
  renderer.draw(list, target.Get(), 1.0f);
  REQUIRE(SUCCEEDED(target->EndDraw()));
}
```

- [ ] **Step 2: 跑，确认失败**：构造签名不匹配。

- [ ] **Step 3: 实现**：成员 `ID2D1Factory& factory_`；`draw()` 里 `device_.factory()` → `factory_`；`nullptr` 检查改为对引用无意义——去掉（引用不可能为空）。

- [ ] **Step 4: 跑，确认通过**：`--filter render_` 全绿；双后端 ctest 全绿。

- [ ] **Step 5: 提交**

```bash
git commit -am "feat: draw through a Direct2D factory, not a device"
```

---

### Task 5a: 像素 harness 改画进 WIC target

**Files:**
- Modify: `tests/pixel.hpp`, `tests/pixel.cpp`（`harness_device()` → `harness_factory()`；`render_display_list` 全程 WIC target + `Lock`）
- Test: 现有 `test_render_path` / `test_render_text` / `test_render_image` 的像素断言本身即验收

**Interfaces:**
- Produces（`tests/pixel.hpp`）：
  ```cpp
  Microsoft::WRL::ComPtr<ID2D1RenderTarget> make_wic_target(ofd::render::D2dFactory& factory,
                                                           int width, int height);
  ofd::render::D2dFactory& render_factory();   // 取代 render_device()
  ```

- [ ] **Step 1: 写失败用例**（`tests/pixel.cpp` 追加，`Bitmap` 断言）

```cpp
TEST(PixelHarness, pixel_harness_draws_through_a_wic_target) {
  DisplayList list = /* 100×100 白底 + 红色实心矩形 10..49 */;
  const Bitmap b = render_display_list(list, 1.0f);
  CHECK_EQ(b.w, 100);
  CHECK_EQ(b.h, 100);
  CHECK(is_red(b, 30, 30));
}
```

- [ ] **Step 2: 跑，确认失败**（helper 不存在）。

- [ ] **Step 3: 实现**：`render_display_list` = `make_wic_target(factory, canvas_pixels(w,scale), canvas_pixels(h,scale))` → `images.set_target(target.Get())` → `BeginDraw`/`Clear(white)`/`SetTransform(Translation(0, offset_y_dip))`/`renderer.draw(list, target.Get(), scale)`/`EndDraw` → `IWICBitmap::Lock` 逐行拷贝 → `images.clear_target()`。

- [ ] **Step 4: 跑，确认通过**：`--filter render_` 与 `--filter pixel` 全绿；容差不改，若个别断言失败，先怀疑实现而不是放宽容差。

- [ ] **Step 5: 提交**

```bash
git commit -am "test: render pixel harnesses into a WIC bitmap, the same path as export"
```

---

### Task 5b: 导出改走 `ID2D1WicBitmapRenderTarget`（重构，无行为变化）

**Files:**
- Modify: `src/render/d2d_backend.cpp`（`render_page` 整体替换，约 390-470 行）
- Test: `tests/test_backend.cpp`（先加一条钉住现有导出行为的用例）

**Interfaces:**
- 不新增公开接口；`render_page` 契约不变（premultiplied BGRA over white，`stride == width * 4`，失败时 `out` 清零 + `*error`）。
- 这是一次**重构**：对外行为一字不变，所以守卫是现有 `export_*` / `render_page_*` / 像素套件。按 TDD 的做法，先写一条"钉住当前行为"的用例（它在改前就该通过，通过本身就说明这个用例没有说谎），再换实现机制，改完它和套件仍然全绿。

- [ ] **Step 1: 写钉住行为的用例**（`tests/test_backend.cpp`）

```cpp
TEST_REQUIRES_BACKEND(Direct2D, backend_render_page_exports_bgra_over_white) {
  D2dBackend backend(std::make_unique<D2dDevice>(D2dDevice::create()));   // 本任务仍是旧构造
  const DisplayList list = ink_page();            // 现有 helper
  Bitmap out;
  std::string error;
  REQUIRE(backend.render_page(list, 1.0f, 96, &out, &error));
  CHECK_EQ(out.stride, out.width * 4);
  CHECK_EQ(out.pixels.size(), static_cast<std::size_t>(out.width) * out.height * 4);
  CHECK_EQ(out.pixels[3], 255);                  // 白底：premultiplied 白 = 四个 0xFF
}
```

- [ ] **Step 2: 跑，确认它通过（重构的起点）**

Run: `./build/Debug/ofdview_tests.exe --filter render_page`
Expected: PASS。若不通过，先修用例（说明契约本来不是这样），再动手。

- [ ] **Step 3: 实现**：`render_page` = `factory_->wic()->CreateBitmap(...)` → `factory_->factory()->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)` → `images_->set_target(target.Get())` → `BeginDraw`/`Clear(white)`/`renderer_->draw(list, target.Get(), scale)`/`EndDraw` → `bitmap->Lock(...)` 逐行拷贝 → `images_->clear_target()`（scope guard）。`props` = `RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, PixelFormat(B8G8R8A8_UNORM, PREMULTIPLIED), 96, 96, USAGE_NONE, FEATURE_LEVEL_DEFAULT)`。

- [ ] **Step 4: 跑，确认通过**：`--filter render_page` 与 `--filter export` 全绿（钉行为用例在改前后都通过）；双后端 ctest 全绿。

- [ ] **Step 5: 提交**

```bash
git commit -am "feat: export a page through a WIC bitmap render target"
```

---

### Task 5c: 窗口表面换成 `ID2D1HwndRenderTarget`，删掉设备

**Files:**
- Modify: `src/render/d2d_backend.hpp`（成员与测试缝）、`src/render/d2d_backend.cpp`（attach/detach/resize/paint/lost/recover/reset_document）
- Modify: `src/render/backend.hpp`（`paint`/`lost`/`recover` 注释）、`src/render/backend.cpp`（`create_direct2d` 构造）
- Test: `tests/test_backend.cpp`、`tests/test_view.cpp:403-404,602-619`、`tests/test_view_input.cpp:452-454`

**Interfaces:**
- Produces:
  ```cpp
  class D2dBackend final : public Backend {
   public:
    D2dBackend();                       // 建工厂/字体/图片/渲染器，失败抛 RenderError（沿用今天形状）
    void set_rebuild_failure_for_testing(bool fail) noexcept;   // FontProvider 构造失败
    void set_target_failure_for_testing(bool fail) noexcept;    // 建 target 失败
    bool has_surface_for_testing() const noexcept;              // target_ != nullptr
    ID2D1HwndRenderTarget* target_for_testing() const noexcept;
  };
  ```
- 删：`device_for_testing()`。

- [ ] **Step 1: 写失败用例**（`tests/test_backend.cpp` 改写两个 D2D 用例）

```cpp
TEST_REQUIRES_BACKEND(Direct2D, backend_lost_is_only_recreate_target) {
  D2dBackend backend;
  CHECK(backend.lost(D2DERR_RECREATE_TARGET));
  CHECK(!backend.lost(S_OK));
  CHECK(!backend.lost(E_FAIL));
  CHECK(!backend.lost(static_cast<std::int32_t>(0x887A0005)));  // 原 DXGI_ERROR_DEVICE_REMOVED
}

TEST_REQUIRES_BACKEND(Direct2D, backend_recover_keeps_the_fonts) {
  MessageWindow host;
  D2dBackend backend;
  const DisplayList list = ink_page();
  PagePlacement placement;
  const Frame frame = one_page_frame(list, &placement);
  REQUIRE(backend.attach(host.get(), 320, 240, 96));
  CHECK_EQ(backend.paint(frame), S_OK);
  ID2D1HwndRenderTarget* const before = backend.target_for_testing();
  REQUIRE(before != nullptr);
  backend.recover();
  REQUIRE(backend.target_for_testing() != nullptr);
  CHECK(backend.target_for_testing() != before);
  CHECK_EQ(backend.paint(frame), S_OK);
}

TEST_REQUIRES_BACKEND(Direct2D, backend_failed_recover_leaves_nothing_to_paint_on) {
  MessageWindow host;
  D2dBackend backend;
  REQUIRE(backend.attach(host.get(), 320, 240, 96));
  backend.set_target_failure_for_testing(true);
  backend.recover();
  CHECK(backend.target_for_testing() == nullptr);
  PagePlacement placement;
  const DisplayList list = ink_page();
  const Frame frame = one_page_frame(list, &placement);
  CHECK(backend.paint(frame) != S_OK);
}
```

`tests/test_view.cpp`：`device_for_testing()->context()` 改成 `target_for_testing()`，断言 recover 后指针变化。

- [ ] **Step 2: 跑，确认失败**（`D2dBackend` 无默认构造、`lost` 仍认 DXGI 值）。

- [ ] **Step 3: 实现**（严格按设计 §5.2）
  - 删 `std::unique_ptr<D2dDevice> device_`、`#include <d3d11.h>`、`<dxgi1_2.h>`、`swap_chain_`、`make_swap_chain`、`release_swap_chain`、`buffer_width_/buffer_height_`、`create_device_objects`/`release_device_objects`。
  - 加 `std::unique_ptr<D2dFactory> factory_`、`ComPtr<ID2D1HwndRenderTarget> target_`、`bool target_fails_for_testing_`、`bool rebuild_fails_for_testing_`。
  - 构造函数：`factory_ = make_unique<D2dFactory>(D2dFactory::create())` → `create_render_objects()`（fonts→images→renderer，任何一步抛）。
  - `attach`/`resize`/`paint`/`lost`/`recover`/`detach`/`reset_document` 按 §5.2 逐条实现；`paint` 里 `images_->set_target(target_.Get())`。
  - `backend.hpp` 注释：`paint` 的 `DXGI_STATUS_OCCLUDED` 说法删掉（`EndDraw` 成功就是 0）；`lost` 只提 `D2DERR_RECREATE_TARGET`；`recover` 说明"字体不重建、图片随表面丢弃"。
  - `backend.cpp`：`std::make_unique<D2dBackend>()`。

- [ ] **Step 4: 跑，确认通过**：`--filter backend`、`--filter view`、双后端 ctest 全绿。

- [ ] **Step 5: 提交**

```bash
git commit -am "feat: paint the window through an ID2D1HwndRenderTarget"
```

---

### Task 6: 删掉 `D2dDevice`，链接表去掉 d3d11/dxgi，加导入表守卫

**Files:**
- Delete: `src/render/d2d_device.hpp`, `src/render/d2d_device.cpp`
- Create: `tests/test_no_d3d_imports.cpp`
- Modify: `CMakeLists.txt`（源文件列表、`target_link_libraries(ofdview ...)` 去掉 `d3d11 dxgi`、注释改写、测试源文件列表加新文件）、`tests/pixel.hpp`（`D2dDevice` 前置声明 → `D2dFactory`）
- 搜尾：`grep -rn "d2d_device\|D2dDevice\|d3d11\|dxgi" src tests demo CMakeLists.txt`

**Interfaces:**
- Produces: `tests/test_no_d3d_imports.cpp` 里的用例 `the_executable_imports_no_direct3d`.

- [ ] **Step 1: 写失败用例**（`tests/test_no_d3d_imports.cpp`）

```cpp
namespace {
// 读 PE 导入目录里的 DLL 名，返回小写集合。
std::vector<std::string> imported_modules(const std::filesystem::path& exe);
}

TEST(ImportTable, the_executable_imports_no_direct3d) {
  const std::filesystem::path self = ofd::test::current_executable_path();
  for (const std::string& name : imported_modules(self)) {
    CHECK(name != "d3d11.dll");
    CHECK(name != "dxgi.dll");
    CHECK(name != "d3d12.dll");
  }
  // 同目录的 demo 走同一个 ofdview 库，单独确认一次。
  const std::filesystem::path demo = self.parent_path() / "ofdview_demo.exe";
  if (std::filesystem::exists(demo)) {
    for (const std::string& name : imported_modules(demo)) {
      CHECK(name != "d3d11.dll");
      CHECK(name != "dxgi.dll");
      CHECK(name != "d3d12.dll");
    }
  }
}
```

- [ ] **Step 2: 跑，确认失败**：断言在 `d3d11.dll` 上失败（此时还没改链接表）。

- [ ] **Step 3: 实现**
  - 删两个文件；`grep` 收尾所有引用。
  - `CMakeLists.txt`：源文件列表去掉 `src/render/d2d_device.cpp`（`d2d_factory.cpp` 已在 Task 1 加入）；`target_link_libraries(ofdview PUBLIC ofd_pugixml d2d1 dwrite windowscodecs ole32 user32 gdi32 gdiplus PRIVATE ofd_zlib shlwapi)`；注释改成"Direct2D 1.0 渲染目标、DirectWrite、WIC 与它们背后的系统 DLL；不再需要 D3D11/DXGI"。
  - 测试源文件列表加 `tests/test_no_d3d_imports.cpp`。
  - PE 解析：`CreateFileW`/`ReadFile` 读整个 exe → `IMAGE_DOS_HEADER` → `IMAGE_NT_HEADERS64` → `DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT]` → 逐个 `IMAGE_IMPORT_DESCRIPTOR.Name` 的 RVA 转文件偏移（用节表 `VirtualAddress`/`PointerToRawData` 换算）→ 读 ASCII 名 → 小写。任何解析失败 `FAIL`（不要静默通过）。

- [ ] **Step 4: 跑，确认通过**

Run: `./build/Debug/ofdview_tests.exe --filter imports`
Expected: PASS
Run: `dumpbin /dependents build/Release/ofdview_demo.exe`（Release 重建后）
Expected: 列表里没有 `d3d11.dll` / `dxgi.dll`。

- [ ] **Step 5: 提交**

```bash
git add -A && git commit -m "build: drop the Direct3D device, and guard the import table against it"
```

---

### Task 7: 文档与性能

**Files:**
- Modify: `README.md`（Dependencies、Render backends、性能段、Known limitations 中的 D2D 描述）、`CMakeLists.txt` 已改注释、`docs/superpowers/specs/2026-12-03-ofd-viewer-design.md:163-168`（加修订说明）、`docs/superpowers/specs/2026-12-05-d2d-1-0-render-targets-design.md` §12 实现状态
- 不再改代码。

- [ ] **Step 1: 量性能**：`for i in $(seq 20); do ./build/Release/ofdview_demo.exe --backend direct2d --export-png fapiao.ofd /tmp/p.png; done`，同样跑 gdiplus，记录每次耗时中位数。

- [ ] **Step 2: 写文档**：README 的依赖/说明加"Direct2D 后端走 1.0 渲染目标，工程不链接 D3D11/DXGI"；把旧性能数字换成 Step 1 的实测（两组都测，注明机器出处的口径与现在一致："包含进程启动、设备创建与 PNG 编码"）；`2026-12-03` 的设计文档在 D2D 段落加一行"2026-12-05 修订：已退回 1.0 渲染目标，见 `2026-12-05-d2d-1-0-render-targets-design.md`"。

- [ ] **Step 3: 全量验证**

Run: `ctest --test-dir build -C Release --output-on-failure`
Expected: `ofdview_tests_direct2d` 与 `ofdview_tests_gdiplus` 都 Passed。
Run: `./build/Release/ofdview_demo.exe --backend direct2d fapiao.ofd`（人工：开、翻页、缩放、导出 PNG）。

- [ ] **Step 4: 提交**

```bash
git commit -am "docs: record the 1.0 render target and the measured export times"
```
