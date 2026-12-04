# 渲染后端（Direct2D / GDI+）实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 在现有 Direct2D 渲染之外增加一个 GDI+ 后端，两套实现共用一个 `Backend` 接口，后端在 `ofd_view_create` 时由调用者指定（AUTO / DIRECT2D / GDIPLUS），之后不可变。

**Architecture:** 抽象下沉到"一帧"：`ViewCore` 只说"把这几页画在这些位置、这个缩放"，`Backend` 自己管理表面（D2D 是 DXGI flip 交换链 + `ID2D1DeviceContext`；GDI+ 是 HDC + 双缓冲 `Gdiplus::Bitmap`）、设备恢复、离屏导出。现有 `D2dDevice`/`D2dRenderer`/`FontProvider`/`ImageCache` 成为 `D2dBackend` 的内部件，继续对 D2D 专用测试公开。GDI+ 侧新增 `GdiPlusBackend` 与它自己的字体、图片、绘制实现。

**Tech Stack:** C++20、MSVC v145、Windows SDK 10.0.26100、Direct2D/DirectWrite/WIC/DXGI、GDI+（`gdiplus.lib`）、CMake、自研测试框架。

**Spec:** `docs/superpowers/specs/2026-12-04-render-backends-design.md`

## Global Constraints

- 语言/编译：C++20，`/std:c++20 /permissive- /W4 /WX /utf-8`，MSVC v145；x64；Windows 10 1809+。
- 依赖：C++ 标准库 + Windows SDK + zlib + pugixml；GDI+ 走系统 `gdiplus.lib`。**不新增第三方库**。
- 分层：`src/ofd/**` 不得包含任何 Windows 头文件；两个后端都只消费 `DisplayList`。
- ABI：`ofd_view_options` 只允许**尾部追加**字段并尊重 `struct_size`（老宿主传小结构 ⇒ `backend = AUTO`）；`ofd_status` 只允许尾部追加；现有函数签名不改。
- 后端选择：`ofd_view_create` 时定，之后不可变；**没有** `ofd_view_set_backend()`；显式指定失败返回 `OFD_E_BACKEND_UNAVAILABLE`，绝不静默替换。
- 失败粒度：单个 item 画失败只丢该项并计数；只有表面级失败才 `recover()`（D2D 的 `lost()` / GDI+ 的恢复）。
- 文本编码：内部 UTF-8；GDI+ 绘制路径统一 `Gdiplus::UnitPixel`，DIP→像素由后端自行乘 DPI 比例。
- COM/GDI+：COM 用 `Microsoft::WRL::ComPtr`；`GdiplusStartup` 进程内一次（静态初始化器），`GdiplusShutdown` 不做（进程退出即可）。
- 颜色字：`0xAARRGGBB`（小端存储 = B,G,R,A），GDI+ 侧直接拆成 `Gdiplus::Color(a,r,g,b)`。
- 测试：`OFDVIEW_BACKEND=direct2d|gdiplus` 选择后端；D2D 专用测试用 `TEST_REQUIRES_BACKEND(Direct2D, name)` 标记，GDI+ 那一遍用 `--skip-backend direct2d` 跳过。
- 构建/测试命令（全文统一）：
  ```bash
  cmake --preset vs2026-x64
  cmake --build build --config Debug --parallel
  ctest --test-dir build -C Debug --output-on-failure
  ```
  单测筛选：`./build/Debug/ofdview_tests.exe --filter <子串>`。
- 源文件保持纯 ASCII（`/utf-8` 已开，但注释与字符串一律 ASCII）。

## Review Focus

五类最可能在"能跑通"之后咬到真实宿主的情形，各自由指定 Task 的测试钉住。

1. **GDI+ 的 `DrawString` 在字形两侧加 padding，逐字符定位会累积漂移** — 期望：一段 20 字的 run 在 GDI+ 下右边界与 D2D 相差 ≤ 3%（Task 6）。
2. **嵌入字体字节的生命周期** — `PrivateFontCollection::AddMemoryFont` 要求内存常驻；文档切换后旧字体不能留在集合里、新字体不能悬空（Task 6 + `reset_document()`）。
3. **一个坏 item 让整页 GDI+ 变白** — 期望：越界路径、GDI+ 拒绝的 pen 组合只丢该项，页面其余照画（Task 4）。
4. **老宿主传旧的 `ofd_view_options`** — 期望：`struct_size` 小的时候 `backend` 读到的是 AUTO 的默认值，绝不读到栈上垃圾（Task 7）。
5. **DPI 变化 / 窗口尺寸变化后残留上一帧** — 期望：`resize` 之后下一次 `paint` 整个客户区都是新帧，没有旧内容露出来（Task 3）。

---

### Task 1: `Backend` 接口，D2D 实现包进去（行为零变化）

**Files:**
- Create: `src/render/backend.hpp`, `src/render/d2d_backend.hpp`, `src/render/d2d_backend.cpp`, `tests/test_backend.cpp`
- Modify: `CMakeLists.txt`（新增 `src/render/d2d_backend.cpp`，测试新增 `tests/test_backend.cpp`）

**Interfaces:**
- Consumes: `ofd::DisplayList`、`D2dDevice`、`D2dRenderer`、`FontProvider`、`ImageCache`（现有）。
- Produces:
  ```cpp
  namespace ofd::render {

  enum class BackendKind { Direct2D, GdiPlus };
  std::string_view to_string(BackendKind kind) noexcept;   // "direct2d" / "gdiplus"

  struct PagePlacement {
    const ofd::DisplayList* list{nullptr};
    float x_dip{0.0f};
    float y_dip{0.0f};
    float scale{1.0f};
  };

  struct Frame {
    std::span<const PagePlacement> pages;
    std::uint32_t background_bgra{0xFFFFFFFFu};
  };

  struct Bitmap {
    int width{0};
    int height{0};
    int stride{0};                 // always width * 4
    std::vector<std::uint8_t> pixels;   // PBGRA
  };

  // Test seam: return false to make create() treat `kind` as unavailable. Null clears it.
  using BackendProbe = bool (*)(BackendKind);
  void set_backend_probe_for_testing(BackendProbe probe) noexcept;

  class Backend {
   public:
    virtual ~Backend() = default;
    virtual BackendKind kind() const noexcept = 0;

    virtual bool attach(HWND hwnd, int width_px, int height_px, unsigned dpi) = 0;
    virtual void detach() noexcept = 0;
    virtual bool resize(int width_px, int height_px, unsigned dpi) = 0;

    virtual std::int32_t paint(const Frame& frame) = 0;          // presents; returns backend status
    virtual bool lost(std::int32_t status) const noexcept = 0;   // recoverable: recover() then retry
    virtual void recover() = 0;

    virtual void reset_document() = 0;   // drops per-document fonts/images, keeps the surface

    virtual bool render_page(const ofd::DisplayList& list, float scale, unsigned dpi,
                             Bitmap* out, std::string* error) = 0;
  };

  // `requested` Direct2D/GdiPlus: exactly that backend or nullptr (never the other one).
  // `requested` Direct2D with `allow_fallback`: D2D, else GDI+, else nullptr. GdiPlus is never
  // produced when `requested` is Direct2D and `allow_fallback` is false.
  std::unique_ptr<Backend> create(BackendKind requested, bool allow_fallback, std::string* error);
  }
  ```
  `D2dBackend`（`src/render/d2d_backend.hpp`）：`explicit D2dBackend(std::unique_ptr<D2dDevice>)`，其余按上面的接口实现。`D2dDevice`/`D2dRenderer`/`FontProvider`/`ImageCache` 仍是公开类型（D2D 专用测试直接使用）。

- [ ] **Step 1: 先写接口与失败测试**

`backend.hpp` 按上面的签名实现（`create` 先只支持 `Direct2D`；`GdiPlus` 返回 `nullptr` 且 `*error = "gdiplus backend is not implemented yet"`）。
`tests/test_backend.cpp`：
```cpp
TEST(backend_creates_direct2d)          // create(Direct2D,false,&err) 非空，kind()==Direct2D
TEST(backend_explicit_gdiplus_is_unavailable_for_now)  // create(GdiPlus,true,&err) == nullptr 且 err 非空
TEST(backend_probe_can_refuse_direct2d) // probe 返回 false 时 create(Direct2D,false) == nullptr，err 非空
TEST(backend_to_string_names_the_kinds) // to_string(Direct2D)=="direct2d"，to_string(GdiPlus)=="gdiplus"
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter backend_`
Expected: 编译失败（`backend.hpp` 未实现 / 目标未加入）。

- [ ] **Step 3: 实现 `D2dBackend`**

- `create()`：`D2dDevice::create()` → `D2dBackend`；异常转 `*error`；`GdiPlus` 分支留待 Task 3，先返回 nullptr。
- `attach()`：`CreateSwapChainForHwnd`（沿用 `view.cpp` 现有代码，flip 顺序、BGRA8、2 buffer，pDevice 用 `device->d3d_device()`）。
- `resize()`：`ReleaseTarget` + `ResizeBuffers` + 重建每帧目标。
- `paint()`：`BeginDraw` → 背景 → 逐 `PagePlacement`：`SetTransform(Translate(x,y) * Scale(scale* dpi_scale))` → `D2dRenderer::draw(*list, context, scale*dpi_scale)` → `EndDraw` → `ReleaseTarget` → `Present(1,0)`；返回 HRESULT。
- `lost()`：`D2DERR_RECREATE_TARGET`、`DXGI_ERROR_DEVICE_REMOVED`、`DXGI_ERROR_DEVICE_RESET` 为真。
- `recover()`：重建 device、renderer、fonts、images 与交换链（现有 `create_device_objects` 逻辑搬过来）。
- `reset_document()`：重建 `FontProvider` 与 `ImageCache`（不改表面）。
- `render_page()`：设备上下文目标位图 + `CPU_READ` 位图 + `Map`（搬到这里的 `render_page_to_bitmap` 实现），`out->stride = width*4`。

- [ ] **Step 4: 跑测试确认通过**

Run: `./build/Debug/ofdview_tests.exe --filter backend_` 然后 `ctest --test-dir build -C Debug --output-on-failure`
Expected: 4 个 `backend_*` 通过；既有 232 个全部仍然通过（此时 view 还没改用 Backend）。

- [ ] **Step 5: 提交**

```bash
git add src/render/backend.hpp src/render/d2d_backend.* tests/test_backend.cpp CMakeLists.txt
git commit -m "feat: a Backend interface, with the Direct2D implementation behind it"
```

---

### Task 2: `ViewCore` 只认 `Backend`

**Files:**
- Modify: `src/view/view_internal.hpp`, `src/view/view.cpp`, `src/api/ofdview_api.cpp`
- Test: 现有 `tests/test_view.cpp`、`tests/test_view_input.cpp`（不改断言，作为"行为零变化"的证据）

**Interfaces:**
- Consumes: Task 1 的 `Backend`/`Frame`/`PagePlacement`/`Bitmap`。
- Produces: `ViewCore::backend`（`std::unique_ptr<ofd::render::Backend>`），以及
  ```cpp
  // 把当前可见页收集成 Frame 并交给后端；返回后端状态码。
  std::int32_t ViewCore::paint_frame();
  // 离屏渲染一页到 PBGRA（导出与测试共用）。
  bool ViewCore::render_page_bitmap(int page0, float zoom, ofd::render::Bitmap* out);
  ```
  `ViewCore` 中不再出现 `ID2D1*`、`IDXGISwapChain1`、`D2dDevice`、`FontProvider`、`ImageCache`。

- [ ] **Step 1: 先改测试可见的接缝（失败测试）**

在 `tests/test_view.cpp` 末尾加：
```cpp
TEST(view_paints_through_its_backend) {
  // 控件的绘制路径不再有 D2D 的对象：后端被换掉时，页面的墨迹来自后端。
  // 用一个真实后端渲染一页长方形，断言导出位图里有红色与蓝色（与 pixel 测试同一份内容）。
}
TEST(view_export_uses_the_same_backend)  // render_page_bitmap 与 ofd_view_render_to_bitmap 尺寸/DPI 一致
```
（第一条此时编译失败：`ViewCore` 仍持有 `D2dDevice`，没有 `backend` 成员。）

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter view_paints_through`
Expected: 编译失败。

- [ ] **Step 3: 把绘制、尺寸、DPI、设备恢复、导出搬到 `Backend`**

- `ViewCore`：`std::unique_ptr<render::Backend> backend;`（替换 `device`/`fonts`/`images`/`renderer`/`swap_chain`/`buffer_width`/`buffer_height`）。
- `create_device_objects()` → `ensure_backend()`：首次 `render::create(BackendKind::Direct2D, false, &err)`（Task 7 再接 options）。
- `paint_frame()`：收集可见页 `std::vector<PagePlacement>`（沿用现有 cull 逻辑；**`PagePlacement::scale` 传 `zoom`，DIP→DIP**——后端自己乘 `dpi/96`，传 `zoom * dpi_scale()` 会在 96 DPI 的测试里看不出来、在 150% 屏上放大 1.5 倍两次），`backend->paint({pages, background})`；`backend->lost(hr)` 时 `backend->recover()` 后重试一次。
- `on_size`/`on_dpi_changed` → `backend->resize(width, height, dpi)`。
- `on_window_destroyed` → `backend->detach()`。
- `open`/`close` → `backend->reset_document()`。
- `render_page_to_bitmap` → `backend->render_page(list, zoom * dpi_scale(), dpi, out, &err)`。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全绿（原有 232 + 新增 2）。`src/view/view.cpp` 中 `grep -c "ID2D1\|IDXGISwapChain\|d2d1_1.h"` 为 0。

- [ ] **Step 5: 提交**

```bash
git add src/view src/api tests/test_view.cpp
git commit -m "refactor: the control paints through a Backend, not through Direct2D"
```

---

### Task 3: GDI+ 后端骨架（表面、双缓冲、导出、恢复）

**Files:**
- Create: `src/render/gdiplus/gdiplus_backend.hpp`, `src/render/gdiplus/gdiplus_backend.cpp`
- Modify: `src/render/backend.hpp`（`create()` 增加 GdiPlus 分支）、`CMakeLists.txt`（新增源文件 + 链接 `gdiplus`）
- Test: `tests/test_backend.cpp`（新增用例）

**Interfaces:**
- Consumes: Task 1 的 `Backend`。
- Produces: `class GdiPlusBackend final : public Backend`，以及私有辅助：
  ```cpp
  // 每个后端实例一个；HBITMAP/Graphics 由它持有，paint 结束即释放。
  struct GdiPlusSurface { Gdiplus::Bitmap backbuffer; Gdiplus::Graphics canvas; };
  ```
  `GdiplusStartup` 在 `gdiplus_backend.cpp` 的静态初始化器里做一次。

- [ ] **Step 1: 写失败测试**

```cpp
TEST(gdiplus_backend_creates)                 // create(GdiPlus,false,&err) 非空，kind()==GdiPlus
TEST(gdiplus_backend_paints_the_background)   // attach 到隐藏窗口，Frame{pages={}}, 背景 0xFF00FF00 ⇒ 位图取回后整片绿
TEST(gdiplus_export_empty_list_is_white)      // render_page(空列表,1,96) 成功，size=width_dip,height_dip，全白，stride==width*4
TEST(gdiplus_backend_resizes_without_stale_pixels) // paint(绿) → resize(更小) → paint(红) ⇒ 全部红
TEST(gdiplus_backend_recovers_once)           // lost(E_FAIL) 为真、lost(0) 为假；recover() 后 paint 仍成功
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter gdiplus_`
Expected: 编译失败（`GdiPlusBackend` 未定义）。

- [ ] **Step 3: 实现表面与导出**

- `attach`：`Gdiplus::Bitmap(w, h, PixelFormat32bppPARGB)` + `Graphics::FromImage`；`SetPageUnit(UnitPixel)`、`SetSmoothingMode(AntiAlias)`、`SetInterpolationMode(HighQualityBicubic)`、`SetPixelOffsetMode(Half)`。
- `paint`：清背景（`Graphics::Clear(Color(bgra))`）→ 画 `frame.pages`（本任务只画背景，页面内容留空）→ `GetDC(hwnd)` + `Graphics screen(hdc)` + `screen.DrawImage(backbuffer, 0, 0, w, h)` + `ReleaseDC`；返回 `Gdiplus::Status` 对应的 `int32`。
- `resize`：按新尺寸重建 `Bitmap`/`Graphics`（旧的全部释放），保证下一帧铺满。
- `recover`：与 `resize` 同路径，用最近一次尺寸重建。
- `render_page`：新建 `Bitmap(pixel_w, pixel_h, PixelFormat32bppPARGB)`，填充白，画列表（本任务无内容），`LockBits` 读回；`BitmapData::Stride` **可能大于** `width*4`，逐行拷贝到 `out->stride = width*4`。
- `detach`：释放表面。
- `reset_document`：本任务空实现（Task 6 填）。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 新增 5 个 `gdiplus_*` 通过，其余全绿。

- [ ] **Step 5: 提交**

```bash
git add src/render/gdiplus src/render/backend.hpp CMakeLists.txt tests/test_backend.cpp
git commit -m "feat: a GDI+ backend surface that paints, resizes and exports"
```

---

### Task 4: GDI+ 的路径与裁剪

**Files:**
- Create: `src/render/gdiplus/gdiplus_renderer.hpp`, `src/render/gdiplus/gdiplus_renderer.cpp`
- Modify: `src/render/gdiplus/gdiplus_backend.cpp`（`paint`/`render_page` 调用 `draw_list`）
- Test: `tests/test_gdiplus_path.cpp`

**Interfaces:**
- Consumes: `DisplayList` 的 `PathItem`/`ClipItem`/`ClipPopItem`。
- Produces:
  ```cpp
  namespace ofd::render {
  // 把一份显示列表画进 `graphics`（像素坐标，调用方已设置好 DIP→像素的变换）。
  void draw_list(Gdiplus::Graphics& graphics, const ofd::DisplayList& list, float scale,
                 GdiPlusImages& images, GdiPlusFonts& fonts);
  }
  ```

- [ ] **Step 1: 写失败测试**

```cpp
TEST(gdiplus_draws_a_filled_rectangle)     // 红矩形中心像素红、外侧白
TEST(gdiplus_even_odd_fill_leaves_a_hole)  // 两个同心方框 even-odd ⇒ 中心白
TEST(gdiplus_stroke_width_is_applied)      // 1 DIP 线约占 1-2 像素
TEST(gdiplus_dash_pattern_shows_gaps)      // 沿横线采样出现红/白交替
TEST(gdiplus_clip_hides_outside_content)   // ClipItem 外的矩形不出现
TEST(gdiplus_bad_path_is_skipped_not_fatal)// NaN 坐标的路径被丢弃，同页其他项照画
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter gdiplus_draws`
Expected: 编译失败。

- [ ] **Step 3: 实现**

- `PathItem`：`GraphicsPath`（`StartFigure`/`AddLine`/`AddBezier`/`CloseFigure`，`FillModeAlternate` 对应 `even_odd`）；`Transform` 用 `Gdiplus::Matrix`（`transform[6]`，平移已在 DIP）；填充 `SolidBrush(Color(bgra))`；描边 `Pen(brush, stroke_width_dip)` + `SetDashPattern`（`dash` 非空时，长度已按 CTM 缩放）；`round_cap`/`round_join` → `LineCapRound`/`LineJoinRound`。
- `ClipItem`：`state = graphics.Save()` → 构造 `Region`/`GraphicsPath` → `graphics.SetClip(path, CombineModeIntersect)`；把 state 压进本地栈；`ClipPopItem` 弹栈 `Restore`；列表结束时把未弹的全部 `Restore`（与 D2D 的"不配对也不崩"一致）。
- 每个 item 前复用 D2D 侧的 `all_finite` 思想：非有限坐标一律跳过并计数；`FillPath`/`DrawPath` 返回非 `Ok` 时跳过该 item，**不**触发 `recover()`。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 6 个新测试通过，其余全绿。

- [ ] **Step 5: 提交**

```bash
git add src/render/gdiplus tests/test_gdiplus_path.cpp CMakeLists.txt
git commit -m "feat: GDI+ paths, dashes and clips"
```

---

### Task 5: GDI+ 的图片

**Files:**
- Create: `src/render/gdiplus/gdiplus_images.hpp`, `src/render/gdiplus/gdiplus_images.cpp`
- Modify: `src/render/gdiplus/gdiplus_renderer.cpp`（`ImageItem` 分支）
- Test: `tests/test_gdiplus_image.cpp`

**Interfaces:**
- Consumes: `DisplayList::images`（`ImageRequest{resource_id, bytes}`）、`ImageItem`。
- Produces:
  ```cpp
  namespace ofd::render {
  class GdiPlusImages {
   public:
    explicit GdiPlusImages(std::size_t budget_bytes = 64u * 1024 * 1024);
    Gdiplus::Image* get(std::string_view resource_id, std::span<const std::byte> encoded);
    std::size_t used_bytes() const noexcept;
   private:
    // LRU：list<Entry> + unordered_map<string, iterator>；成功解码才计入预算。
  };
  }
  ```

- [ ] **Step 1: 写失败测试**

```cpp
TEST(gdiplus_image_decodes_png_from_memory)
TEST(gdiplus_image_draws_into_the_boundary)   // 象限夹具：四角颜色正确（复用 T12 的 8x8 四象限 PNG）
TEST(gdiplus_image_respects_ctm)              // 旋转 CTM 后象限颜色换位
TEST(gdiplus_image_cache_evicts_over_budget)
TEST(gdiplus_image_invalid_bytes_draws_nothing)
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter gdiplus_image_`
Expected: 编译失败。

- [ ] **Step 3: 实现**

- 解码：`SHCreateMemStream(bytes.data(), bytes.size())` → `Gdiplus::Image(stream)`；失败返回 `nullptr`（不计入缓存、不抛）。
- 绘制：`graphics.SetTransform(matrix_from(item.transform) * pageScale)` → `DrawImage(image, RectF(left, top, w, h))`（负宽高按 min/max 归一，与 D2D 一致）→ 恢复变换。
- 预算：按 `w*h*4` 计，超预算先逐出最旧；正在返回的那一张允许超（软上限，与 D2D 语义相同）。
- 失败粒度：解码失败或 `DrawImage != Ok` 只丢该项。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`

- [ ] **Step 5: 提交**

```bash
git add src/render/gdiplus tests/test_gdiplus_image.cpp
git commit -m "feat: GDI+ image decoding and placement"
```

---

### Task 6: GDI+ 的文字

**Files:**
- Create: `src/render/gdiplus/gdiplus_fonts.hpp`, `src/render/gdiplus/gdiplus_fonts.cpp`
- Modify: `src/render/gdiplus/gdiplus_renderer.cpp`（`GlyphRunItem` 分支）、`src/render/gdiplus/gdiplus_backend.cpp`（`reset_document()`）
- Test: `tests/test_gdiplus_text.cpp`

**Interfaces:**
- Consumes: `GlyphRunItem`（`font_family`/`size_dip`/`utf8`/`advances_dip`/`offsets_y_dip`/`origin_x`/`origin_y`/`color_bgra`/`transform`/`embedded_font`）、`DisplayList::embedded_fonts`。
- Produces:
  ```cpp
  namespace ofd::render {
  class GdiPlusFonts {
   public:
    // Registers one embedded font file under `family`. Keeps a copy of the bytes alive for as
    // long as the collection exists; idempotent per (family, size).
    void add_embedded(std::string_view family, std::span<const std::byte> bytes);
    // Resolves the face for a run: embedded → installed family → a CJK-capable fallback chain.
    // `covers` reports whether the chosen face maps every code point of `text` (via GetGlyphIndicesW).
    Gdiplus::Font* face_for(const GlyphRunItem& run, std::string_view text, bool* fell_back);
    void reset();                 // drops every registration (document changed)
    std::size_t degraded_count() const noexcept;
   private:
    Gdiplus::PrivateFontCollection embedded_;
    // 每 run 的覆盖检查结果缓存，键为 (family, 文本指针内容)
  };
  }
  ```

- [ ] **Step 1: 写失败测试**

```cpp
TEST(gdiplus_text_draws_ink)                  // "WWW" 有非白像素
TEST(gdiplus_text_advances_are_respected)     // advances {0,20,0} ⇒ 第二个字形右移约 20*scale
TEST(gdiplus_text_size_scales_height)         // 字号翻倍，墨迹高度约翻倍（±3px）
TEST(gdiplus_text_embedded_font_renders)      // 用真实字体字节注册成虚构 family，只有嵌入集合能画出来
TEST(gdiplus_text_missing_glyphs_fall_back)   // 请求一个不含中日韩字形的 family，仍能画出汉字（走兜底链）
TEST(gdiplus_text_vertical_label_stacks)      // 只有 DeltaY 的列标签逐字竖排（advances_are_absolute）
TEST(gdiplus_text_survives_reset_document)    // 注册 → reset() → 再注册同一字体仍可画（无悬空）
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter gdiplus_text_`
Expected: 编译失败。

- [ ] **Step 3: 实现**

- 选面链：`add_embedded` 用 `PrivateFontCollection::AddMemoryFont`（自持一份 `std::vector<std::byte>`，pin 住）；`face_for` 顺序 = 嵌入集合匹配 `font_family` → `InstalledFontCollection` 同名 → 兜底链 `Microsoft YaHei`/`SimSun`/`Segoe UI`；用 `GetGlyphIndicesW`（每 run 一次，缓存）判断覆盖，未覆盖就继续往下走并 `++degraded_count_`。
- 绘制：`graphics.SetTransform(residual * pageScale)`（残差绕原点，与 D2D 的 `A = T(-o)·L·T(o)` 同构）；逐码点 `DrawString`，位置由 `origin + Σ advances_dip`（0 = `MeasureString` 的字形宽）与 `offsets_y_dip` 累加；`StringFormat` 用 `StringFormatFlagsNoClip | StringFormatFlagsMeasureTrailingSpaces`，并用 `MeasureString` 对齐首字基线，抵消 GDI+ 的 padding。
- `reset_document`：`GdiPlusFonts::reset()` + `GdiPlusImages` 清空。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 7 个新测试通过，其余全绿。

- [ ] **Step 5: 提交**

```bash
git add src/render/gdiplus tests/test_gdiplus_text.cpp
git commit -m "feat: GDI+ text with embedded fonts and a coverage-checked fallback chain"
```

---

### Task 7: 选择 API、事件、测试双跑与文档

**Files:**
- Modify: `include/ofdview/ofdview.h`, `src/api/ofdview_api.cpp`, `src/view/view_internal.hpp`, `src/view/view.cpp`, `tests/test_framework.hpp`, `tests/main.cpp`, `CMakeLists.txt`, `README.md`, `docs/superpowers/specs/2026-12-04-render-backends-design.md`
- Test: `tests/test_backend.cpp`（扩充）

**Interfaces:**
- Consumes: 全部前序任务。
- Produces:
  ```c
  typedef enum ofd_backend {
    OFD_BACKEND_AUTO = 0, OFD_BACKEND_DIRECT2D = 1, OFD_BACKEND_GDIPLUS = 2
  } ofd_backend;

  typedef struct ofd_view_options {
    uint32_t struct_size;
    uint32_t background_argb;
    uint32_t page_gap_dip;
    uint32_t backend;            /* ofd_backend; 0 when the caller's struct predates this field */
  } ofd_view_options;

  ofd_status ofd_status /* + OFD_E_BACKEND_UNAVAILABLE at the tail */;
  ofd_backend ofd_view_backend(ofd_view* view);   /* never fails; AUTO resolved to the actual one */
  /* event: OFD_EVENT_BACKEND_SELECTED, message "direct2d"|"gdiplus", page_index -1 */
  ```
  测试框架：`TEST_REQUIRES_BACKEND(Direct2D, name)` 与 `--skip-backend direct2d`；`ctest` 注册 `ofdview_tests_direct2d` 与 `ofdview_tests_gdiplus` 两项。

- [ ] **Step 1: 写失败测试**

```cpp
TEST(view_create_with_the_gdiplus_backend)        // options.backend = GDIPLUS ⇒ 打开发票夹具能导出非白位图
TEST(view_create_with_the_direct2d_backend)
TEST(view_backend_reports_the_selection)          // ofd_view_backend() == 请求的那个
TEST(view_backend_event_precedes_doc_opened)      // 回调记录：BACKEND_SELECTED 在 DOC_OPENED 之前，message 正确
TEST(view_explicit_backend_unavailable_returns_error)  // probe 拒绝 GDIPLUS，显式请求 ⇒ OFD_E_BACKEND_UNAVAILABLE
TEST(view_auto_falls_back_to_the_other_backend)   // probe 拒绝 D2D，AUTO ⇒ 成功且 backend() == GdiPlus
TEST(view_old_options_struct_means_auto)          // struct_size = offsetof(backend) ⇒ AUTO，不读越界
TEST(view_semantics_hold_on_gdiplus)              // 在 GDI+ 后端下：打开、翻页、缩放、导出尺寸/DPI 全对
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter view_backend_`
Expected: 编译失败。

- [ ] **Step 3: 实现选择、事件、状态码与测试矩阵**

- `ofd_view_options` 尾部追加 `backend`；`ofdview_api.cpp` 只在 `struct_size` 覆盖到该字段时读它，否则按 `AUTO`。
- `ViewCore` 构造时接 `ofd_backend requested`；`AUTO` 用环境变量 `OFDVIEW_BACKEND` 覆盖（仅测试用）。
- 创建时 `render::create(kind, allow_fallback = (requested == AUTO), &err)`；失败 → `OFD_E_BACKEND_UNAVAILABLE`。
- `ofd_view_backend()` 返回 `backend->kind()`；`AUTO` 解析结果在创建时就固定。
- 事件 `OFD_EVENT_BACKEND_SELECTED`：每次 `open()` 里在 `DOC_OPENED` 之前发出（`message` = `to_string(kind)`，`page_index` = -1），复用现有 `emit` 与 held-report 顺序。
- 测试框架：`TEST_REQUIRES_BACKEND` 注册用例时带后端标记；`main` 解析 `--skip-backend`；把现有 D2D 内部测试（`test_font_provider`、`test_render_path`、`test_render_text`、`test_image_cache`、`test_render_image` 及 `test_view` 中读 `ViewCore::device/swap_chain` 的 4 个用例）逐个加上标记。
- `CMakeLists.txt` 注册两个 ctest 项，分别设 `OFDVIEW_BACKEND` 与 `--skip-backend`。
- README：后端选择小节（含"后端创建后不可变，永久故障需重建控件"）；spec 补"实现状态"。

- [ ] **Step 4: 跑两个后端的全套测试**

Run:
```bash
ctest --test-dir build -C Debug --output-on-failure
./build/Debug/ofdview_tests.exe --skip-backend direct2d | tail -3
```
Expected: 两个 ctest 项都通过；GDI+ 那一遍跳过的用例数 = 标记数（打印出来）。

- [ ] **Step 5: 真实样张人工验收并提交**

`./build/Release/ofdview_demo.exe --export-png fapiao.ofd a.png 1` 与 `OFDVIEW_BACKEND=gdiplus ./build/Release/ofdview_demo.exe --export-png fapiao.ofd b.png 1` 各跑一次，逐张比对：印章、⊗、表格线、竖排列标签都在；`E:\新建文件夹\2.ofd` 第 1/10/40 页同样各跑一次。差异记录进报告。

```bash
git add include src tests CMakeLists.txt README.md docs
git commit -m "feat: choose the render backend at create time, and test both"
```

---

## Self-Review

**1. Spec coverage**

| 设计文档要求 | Task |
|---|---|
| `Backend` 接口与"后端拥有整帧"（§4 A、§5） | 1 |
| D2D 实现包进后端、行为零变化（§12.1） | 1、2 |
| `ViewCore` 只认 `Backend`，含导出/DPI/恢复（§12.2） | 2 |
| GDI+ 表面、双缓冲、恢复、导出（§5、§8） | 3 |
| GDI+ 路径/裁剪/虚线（§8） | 4 |
| GDI+ 图片与预算缓存（§8） | 5 |
| GDI+ 文字：逐字符放置、选面链、嵌入字体、`reset_document`（§8、§13.2、§13.4） | 6 |
| 选择 API、`ofd_view_backend`、事件、`OFD_E_BACKEND_UNAVAILABLE`、`struct_size`（§6） | 7 |
| AUTO 只在创建时回退、无运行时切换（§13.1） | 7 |
| 测试双跑 + D2D 内部测试标记（§9、§13.5） | 7 |
| 失败粒度：item 级 vs 表面级（§8、§13.6） | 3、4、5 |
| 文档（README/spec） | 7 |

**2. Step scan**：每个 Task 第一步都是失败测试（或明确的编译失败），第三步给签名/常量/映射规则而不写整段实现，第四步给可执行命令与期望。没有 "handle edge cases" 这类空步骤。

**3. Type consistency**：`Backend`/`Frame`/`PagePlacement`/`Bitmap`/`BackendKind` 在 Task 1 定义，Task 2/3/7 使用；`ViewCore::paint_frame()` 与 `render_page_bitmap()` 在 Task 2 定义、Task 3 的测试通过 `ofd_view_render_to_bitmap` 间接使用；`GdiPlusImages`/`GdiPlusFonts` 在 Task 5/6 定义并在 `draw_list` 里以引用传入；`to_string(BackendKind)` 在 Task 1 定义、Task 7 用于事件 `message`。

**4. Review Focus**：五条各对应测试——#1 Task 6 `gdiplus_text_advances_are_respected`；#2 Task 6 `gdiplus_text_survives_reset_document` + Task 7 `view_semantics_hold_on_gdiplus`；#3 Task 4 `gdiplus_bad_path_is_skipped_not_fatal`；#4 Task 7 `view_old_options_struct_means_auto`；#5 Task 3 `gdiplus_backend_resizes_without_stale_pixels`。

**5. Proportion**：设计文档约 230 行，计划 7 个任务；实现步骤给签名、映射规则与算法名，不写函数体。

## Execution Handoff

计划已保存到 `docs/superpowers/plans/2026-12-04-render-backends.md`。
