# 渲染后端：Direct2D / GDI+ 运行时可选（设计）

日期：2026-12-04
状态：待批准
上一份设计：`docs/superpowers/specs/2026-12-03-ofd-viewer-design.md`（本文件只描述新增部分，其余沿用）

## 1. 意图与原因

用户要求：控件支持两种渲染后端（现有 Direct2D + 新增 GDI+），**运行时可选**。

原因未明确说明（问过，用户选择先定架构）。因此本设计的目标不是"用 GDI+ 换性能"，而是**在 D2D 不可用、不被允许或宿主只想要 GDI 系输出时，仍有可用的第二实现**。诚实记录三点：
- GDI+ 自 Vista 后基本停止演进，无硬件加速；密排文字页比 D2D 慢 3–10 倍。
- D2D 本身已有 WARP 软件回退，所以 GDI+ 的价值在"环境/合规/宿主约束"，不在"没有显卡"。
- 两套后端的像素输出**不可能一致**（字形光栅化、度量、gamma 都不同），本设计因此不承诺像素等价。

## 2. 目标 / 非目标 / 反目标

### 目标
- 一个 API 之后有两套光栅化实现，选择权在宿主：`AUTO`（默认）/ `DIRECT2D` / `GDIPLUS`。
- `AUTO` = **只在创建时**决定：先试 D2D（含 WARP），建不起来才退 GDI+，并告知宿主（查询 + 事件）。
  控件运行期间**不切换后端**（用户明确不要运行时切换）：D2D 之后若永久失败，只报 `OFD_EVENT_ERROR`，
  宿主若想要 GDI+ 就销毁并按显式后端重建控件。显式指定的后端失败则 `ofd_view_create` 直接报
  `OFD_E_BACKEND_UNAVAILABLE`，不偷偷替换。
- 两后端共享同一 `DisplayList`、同一控件语义：滚动、缩放、翻页、键盘、事件、DPI、设备丢失恢复、离屏导出（尺寸/DPI/字节序相同）。
- 现有 232 个测试在**两个后端下都必须通过**；像素测试按后端各自的容差。
- C ABI 只增不改：`ofd_view_options` 追加 `backend` 字段（`struct_size` 协议已允许这样做）。

### 非目标
- 跨后端像素一致，或"GDI+ 看起来和 D2D 一样"。
- GDI+ 性能追平 D2D；GPU 加速；把页面缓存成位图作为默认策略。
- 第三后端（Web/PDF/Direct3D）、非 Windows、EMF/打印驱动输出。
- 把 GDI+ 做成编译期选项（用户已明确要运行时）。

### 反目标（技术上能跑也算失败）
- 宿主显式要求 `GDIPLUS` 或 `DIRECT2D`，却被静默换成另一个。
- 两个后端的 API 形状不同（例如只有 GDI+ 才有的选项或状态码）。
- 换后端后滚动/缩放/翻页行为不一样（同一份状态机，两种表现）。
- GDI+ 后端只在演示环境能跑：导出、DPI 变化、设备重建三条路径任一缺失都算失败。

## 3. 约束

| 约束 | 值 |
|---|---|
| 语言/编译 | C++20，`/W4 /WX /permissive- /utf-8`，MSVC v145 |
| 平台 | Windows 10 1809+ / Windows 11，x64 |
| 依赖 | 标准库 + Windows SDK + zlib + pugixml；GDI+ 走系统 `gdiplus.lib`（Windows 组件，不算第三方） |
| 分层 | `src/ofd/**` 仍不得包含任何 Windows 头文件；两个后端都只消费 `DisplayList` |
| ABI | `ofd_view_options` 只能追加字段并尊重 `struct_size`；现有函数签名不变 |
| 线程 | 全部在窗口线程；GDI+ 的 `GdiplusStartup` 进程内一次 |
| 测试 | 同一份测试二进制，靠环境变量选后端；像素容差按后端配置 |

## 4. 方案与取舍

**A. 后端拥有整帧（选中，用户确认）** — 控件只说"把这一页画在这个位置、这个缩放"，后端自己管理表面（D2D：DXGI flip 交换链 + 设备上下文；GDI+：HDC + 双缓冲位图）、设备丢失、呈现。抽象接口约 8 个方法。
- 取舍：约 400 行 view 代码下沉（净迁移），换来 `ViewCore` 完全不了解 DXGI/HDC。这是唯一能让"两套后端"不互相污染的切法。

**B. 抽象在 item 级** — 保留 `Renderer::draw(list, target, scale)`，只把 `ID2D1RenderTarget*` 换成抽象 `Canvas`；表面仍留在 view 里用 if/else 分支。
- 取舍：改动小（约 150 行），但表面生命周期本质上是后端特有的（交换链 vs HDC 双缓冲），`view.cpp` 会长出两套 paint/resize/DPI/设备重建分支——恰是最容易被后续改动搞坏的部位。**排除**。

**C. 编译期两套** — `OFDVIEW_BACKEND=D2D|GDI+`。零运行时开销，但违反"运行时可选"。**排除**。

## 5. 接口

新增 `src/render/backend.hpp`（平台相关，位于 render 层）：

```cpp
namespace ofd::render {

enum class BackendKind { Direct2D, GdiPlus };

// A page to paint, in DIP: where its top-left goes and how much it is scaled. `scale` is the
// page's zoom in DIP-to-DIP terms; the backend multiplies by the surface's DPI scale.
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

// One page rasterised for export: PBGRA, 4 bytes per pixel, rows `stride` bytes apart.
struct Bitmap {
  int width{0};
  int height{0};
  int stride{0};
  std::vector<std::uint8_t> pixels;
};

class Backend {
 public:
  // Tries `preferred`; with `allow_fallback`, an AUTO request that cannot create Direct2D
  // falls back to GDI+. A specific request never falls back: it fails instead.
  static std::unique_ptr<Backend> create(BackendKind requested, bool allow_fallback,
                                         std::string* error);

  virtual ~Backend() = default;
  virtual BackendKind kind() const noexcept = 0;

  // Window surface. `dpi` is the window's DPI; the backend derives its own pixel scale.
  virtual bool attach(HWND hwnd, int width_px, int height_px, unsigned dpi) = 0;
  virtual void detach() noexcept = 0;
  virtual bool resize(int width_px, int height_px, unsigned dpi) = 0;

  // Paints one frame into the window surface and presents it. Returns the backend's own
  // failure code; `lost()` says whether it means "rebuild everything and try again".
  virtual std::int32_t paint(const Frame& frame) = 0;
  virtual bool lost(std::int32_t status) const noexcept = 0;   // recoverable: rebuild and retry
  virtual void recover() = 0;   // drop the device, rebuild on the next paint/attach

  // Drops per-document state -- registered embedded fonts, cached images -- while keeping the
  // window surface alive. Called on every open() and close(): font registration is append-only
  // and image entries are keyed by resource id, so both would otherwise leak across documents.
  virtual void reset_document() = 0;

  // Offscreen export of one page at `scale` DIP-to-pixel, on a white background.
  virtual bool render_page(const ofd::DisplayList& list, float scale, unsigned dpi,
                           Bitmap* out, std::string* error) = 0;
};
}
```

要点：
- `ViewCore` 只持有 `std::unique_ptr<render::Backend>`，不再出现 `ID2D1*`、`IDXGISwapChain1`、`BeginPaint` 之外的东西。
- 字体与图片缓存是后端内部实现（D2D 用 DirectWrite/WIC，GDI+ 用 GDI+/`PrivateFontCollection`），不再出现在跨层接口里；`DisplayList::embedded_fonts`/`images` 由后端自己注册。
- `D2dRenderer`、`FontProvider`、`ImageCache` 保留为 D2D 后端的**内部**组件（`D2dBackend` 持有它们）；`tests/pixel.*` 改为通过 `Backend::render_page` 取图。

## 6. 选择与告知

- `ofd_view_options` 追加 `uint32_t backend;`（0 = AUTO，1 = D2D，2 = GDI+），新枚举 `ofd_backend { OFD_BACKEND_AUTO, OFD_BACKEND_DIRECT2D, OFD_BACKEND_GDIPLUS }`。老宿主传较小的 `struct_size` ⇒ 按 AUTO 处理。
- 新增 `ofd_backend ofd_view_backend(ofd_view*)`：返回**实际**使用的后端（控件生命周期内不变）。
- 不提供 `ofd_view_set_backend()`：后端在创建时定下，之后不可变。
- 新增事件 `OFD_EVENT_BACKEND_SELECTED`：在**每一次 `ofd_view_open` 里、`OFD_EVENT_DOC_OPENED` 之前**发出
  （控件创建时宿主还没有回调，那里发等于丢）。后端在控件生命周期内不变，所以重复发只是让每次打开都
  能拿到当前后端，不表示切换。`message` 是 `"direct2d"` / `"gdiplus"`，`page_index` 为 -1；结构体不动。
- 显式请求失败：`ofd_view_create` 返回 `OFD_E_STATUS` 中新增的 `OFD_E_BACKEND_UNAVAILABLE`（枚举尾部追加，二进制兼容）。
- 测试/无 API 路径：环境变量 `OFDVIEW_BACKEND=gdiplus|direct2d`，仅当 `options.backend == AUTO` 时生效。

## 7. 文件结构

```
src/render/backend.hpp                Backend / Frame / PagePlacement / Bitmap / BackendKind
src/render/d2d_backend.{hpp,cpp}      D2dBackend：把现有 device/renderer/fonts/images 包起来
src/render/d2d_device.{hpp,cpp}       保留（成为 D2dBackend 的内部件）
src/render/d2d_renderer.{hpp,cpp}     保留（同上，加一个"画到任意 target"的入口）
src/render/font_provider.{hpp,cpp}    保留（D2D 专用）
src/render/image_cache.{hpp,cpp}      保留（D2D 专用）
src/render/gdiplus/gdiplus_backend.{hpp,cpp}   表面、双缓冲、导出、设备重建
src/render/gdiplus/gdiplus_renderer.cpp        逐项消费 DisplayList（路径/裁剪/图片/文字）
src/render/gdiplus/gdiplus_fonts.{hpp,cpp}     嵌入字体注册 + UTF-8→GDI+ 字形放置
src/render/gdiplus/gdiplus_images.{hpp,cpp}    内存流解码 + 预算缓存
src/view/view.cpp                    只认 Backend；删掉 DXGI/设备上下文相关代码
src/api/ofdview_api.cpp              options 解析、backend 查询、事件
tests/pixel.*                        改为 backend 驱动的 render_page
tests/test_backend.cpp               选择、回退、查询、事件、每后端冒烟
```

## 8. 后端映射表（实现依据）

| DisplayList | Direct2D（现状） | GDI+ |
|---|---|---|
| `GlyphRunItem` | `DrawGlyphRun`（DirectWrite 整形、嵌入字体经 `IDWriteInMemoryFontFileLoader`） | 逐字符 `Graphics::DrawString`：每个码点一次，位置由 `advances_dip`（0 = 字体度量）与 `offsets_y_dip` 累加；`transform` 残差用 `SetTransform` 绕原点；字号 = `size_dip`。**选面链**：嵌入字体 → 已安装的同名字体 → 覆盖检查（每个 run 用一次 `GetGlyphIndicesW`，缓存 `(family, text)` 结论）→ 兜底链 `Microsoft YaHei / SimSun / Segoe UI`；GDI+ 自己不做字体链接，缺字形会画成豆腐，所以这一步必须有 |
| `PathItem` | `ID2D1PathGeometry` + `FillGeometry`/`DrawGeometry` | `GraphicsPath`（`AddBezier`/`AddLine`/`StartFigure`/`CloseFigure`），`FillModeAlternate` = even-odd；`Pen` 宽 `stroke_width_dip`，`SetDashPattern` 用 `dash` 元组 |
| `ImageItem` | `ID2D1BitmapBrush` + `FillRectangle` | `Gdiplus::Image::FromStream` → `DrawImage(InterpolationModeHighQualityBicubic)`，矩阵取自 `transform` |
| `ClipItem`/`ClipPopItem` | `PushLayer` + geometry mask | `Graphics::SetClip(GraphicsPath, CombineModeIntersect)` + `GraphicsState` 栈（`Save`/`Restore`） |
| 颜色 `0xAARRGGBB` | 分量拆成 `D2D1_COLOR_F` | `Gdiplus::Color(a, r, g, b)`（同一字节序，直接拆） |
| 平移/缩放 | `SetTransform(scale)` 组合 | 统一走像素坐标：`SetPageUnit(UnitPixel)`，DIP→像素由后端乘 DPI 比例，不依赖 GDI+ 的 DPI 逻辑 |
| 表面 | DXGI flip 链 + `ID2D1DeviceContext` | 后备 `Gdiplus::Bitmap(32bppPARGB)` + `Graphics::FromImage`，画完 `DrawImage` 一次 blit 到 HDC，避免闪烁 |
| 设备丢失 | `D2DERR_RECREATE_TARGET` / `DXGI_ERROR_DEVICE_REMOVED` | 无对应概念。**失败分两级**：单个 item 画失败（越界路径、GDI+ 拒绝的 pen/dash 组合）只丢该项并计数，页面其余照画——与 D2D 的 `all_finite` 守卫同一粒度；只有表面级失败（后备位图/`Graphics`/HDC blit）才 `recover()` |
| 导出 | 设备上下文目标位图 + `CPU_READ` 位图取回 | 直接对 `Bitmap(32bppPARGB)` 绘制，`LockBits` 转 PBGRA 取回 |

**关键取舍（文字）**：GDI+ 的公开 API 不提供"码点 → 字形索引"的查询，`DrawDriverString` 需要字形索引；用它就得先借 GDI 的 `GetGlyphIndicesW` + `SelectObject` 造一个 HDC/字体，再拿 advance，跨 API 的坑很多。本设计选择**逐字符 `DrawString`**：实现简单、位置精确、行为可预测，代价是每字一次调用（一页 2000 字约 40–80ms）。`DrawDriverString` 列为后续可选优化，不进 v1。

## 9. 测试策略

- **语义测试双跑**：`ctest` 注册两个测试项，同一个 `ofdview_tests.exe`，一个设 `OFDVIEW_BACKEND=direct2d`，一个设 `gdiplus`。
- **后端内部测试留在 D2D**：`test_font_provider`、`test_render_path`、`test_render_text`、`test_image_cache`、
  `test_render_image` 以及 `test_view` 中直接读 `ViewCore::device/swap_chain` 的用例，断言的是 D2D 的
  `DrawGlyphRun`/交换链/资源域契约，`Backend` 接口里没有也不该有。给它们加标记
  `TEST_REQUIRES_BACKEND(Direct2D, ...)`，GDI+ 的 ctest 项用 `--skip-backend direct2d` 跳过；
  其余全部双跑。``
- **像素测试按后端**：`tests/pixel.*` 改为 `render_page(backend, list, scale)`。容差：D2D ±2/通道（现状），GDI+ ±6/通道（AA 与 gamma 不同）；断言从"精确像素值"放宽为"该有色/无色 + 区域墨迹占比"，仅对结构断言（几何、裁剪、层序）保持严格。
- **注入缝**：`backend.hpp` 暴露 `void set_backend_probe_for_testing(bool (*)(BackendKind))`（仅测试用，
  与现有 `inject_paint_failure` 同一性质），否则"CI 机器上 D2D 永远建得起来"就意味着回退路径无法被测。
- **新增测试**：后端选择（AUTO 成功 / AUTO 回退 / 显式 D2D 失败返回 `OFD_E_BACKEND_UNAVAILABLE` / 显式 GDI+ 成功）、`ofd_view_backend()` 返回值、`OFD_EVENT_BACKEND_SELECTED` 在 `DOC_OPENED` 之前、同一 `DisplayList` 在两个后端下都产出非空墨迹且边界框接近（±5%）。
- **不测**：跨后端逐像素一致；GDI+ 的绝对耗时（只记录，不设门槛）。
- 真实样张（发票 `fapiao.ofd`、Foxit 手册 `2.ofd`）在两个后端下各导出一次，人工比对，作为验收的一部分（不入库）。

## 10. 风险与已定对策

| 风险 | 对策 |
|---|---|
| GDI+ 的 `DrawString` 每字一次，密排页慢 | v1 接受；测量后若 >150ms/页，再评估 `DrawDriverString` + `GetGlyphIndicesW` |
| `PrivateFontCollection::AddMemoryFont` 要求进程内内存常驻 | 字体字节由 `DisplayList::embedded_fonts` 持有，后端在注册时复制一份并保活到后端销毁 |
| GDI+ 的 `DrawString` 会在字形两侧加 padding，位置偏移 | 统一 `StringFormat`（`StringFormatFlagsNoClip | MeasureTrailingSpaces`）并在实现里用 `MeasureString` 校准首字原点；像素测试的墨迹边界断言可以兜住 |
| GDI+ 对非有限坐标、超大 CTM 的行为不明 | 复用 `all_finite` 守卫，丢弃坏项而不是让整帧失败 |
| 双后端让 view 的条件分支重新长出来 | `ViewCore` 只允许出现 `backend->...` 与 `backend->lost(status)`，不允许出现 `if (kind == GdiPlus)`；`kind()` 仅供事件与查询 |
| `ofd_view_options` 增长破坏 ABI | 只在尾部追加并尊重 `struct_size`；老宿主行为不变（AUTO） |

## 11. 留给实现者

- GDI+ 的 dash/join/cap 与 D2D 的细微差异如何映射（例如 GDI+ 的 `DashStyle` 只支持预设，必须用 `SetDashPattern`）。
- 像素容差的具体数值与断言写法。
- 后备位图是否复用一帧还是每次重建（性能 vs 简单）。
- `Bitmap` 的 `stride` 对齐策略（GDI+ 的 `BitmapData::Stride` 可能大于 `width*4`）。

## 12. 交付顺序（写计划时细化）

1. 抽出 `Backend` 接口，把现有 D2D 实现包成 `D2dBackend`（行为零变化，232 测试全绿）。
2. `ViewCore` 改为只认 `Backend`（含导出、DPI、设备丢失三条路径）。
3. GDI+ 后端：表面 + 路径/裁剪 → 图片 → 文字（按此顺序，每步可测）。
4. 选择/查询 API + 事件 + 环境变量 + 新状态码。
5. 测试双跑 + 容差分层 + 真实样张人工验收 + 文档（README/规格）。

## 13. 构建者复核提出的问题（已定）

一位不了解本项目的人拿到本文件后被要求"据此做计划"，提出六个会改变计划的问题。逐条裁定如下（前五条是我的决定，第六条已在 §9 落地）：

1. **AUTO 何时回退，能不能在运行中回退？** 只在**创建时**回退一次（`D3D11CreateDevice`、交换链首次
   创建、或 GDI+ 的 `GdiplusStartup` 失败 ⇒ 试另一个）。运行中不切换后端：用户明确不要运行时切换，
   所以控件不做"换装"逻辑，`paint()` 只有 `lost()`（可恢复：重建后重画）一种失败语义；永久失败只报
   `OFD_EVENT_ERROR`。代价：宿主若遇到驱动级永久故障，需要按显式后端重建控件——这一条写进 README。
2. **后端跨文档的生命周期？** 后端与表面**跨文档存活**（避免每次 open 重建 D3D 设备/交换链），
   新增第 9 个方法 `reset_document()` 在 open/close 时清掉字体注册与图片缓存。接口因此比 §5 初稿多一个方法，
   这是复核推翻"8 个方法"的地方，记录在此。
3. **`BACKEND_SELECTED` 何时送达？** 每次 `open()` 内、`DOC_OPENED` 之前；AUTO 中途切换后再发一次。
4. **GDI+ 的字体匹配要做到什么程度？** 与 D2D 同一条优先级（嵌入 → 系统同名 → 兜底链），并用
   `GetGlyphIndicesW` 每 run 做一次覆盖检查，避免 CJK 缺字形变成豆腐。这是本任务里最容易被低估的一块。
5. **那 ~45 个 D2D 内部测试怎么办？** 保留，标记为需要 Direct2D，GDI+ 那一遍跳过；共享语义测试与
   后端无关的像素测试双跑。不为了"双跑"去削弱 D2D 的契约测试。
6. **GDI+ 的失败粒度？** 单 item 失败丢该项，表面级失败才 `recover()`（已在 §8 写明）。

## 14. 实现状态（2026-12-04）

设计已全部实现，七个任务完成于分支 `feat/render-backends`；`src/ofd/**` 未改动。

**与本文一致的落地**
- `src/render/backend.hpp`：`Backend` 接口、`create(requested, allow_fallback, error)`、`BackendProbe`
  测试缝（与 `inject_paint_failure` 同一性质）。`ViewCore` 只持有 `std::unique_ptr<render::Backend>`，
  源码中没有任何 `if (kind == ...)` 分支；`kind()` 只供事件与查询。
- 两个后端：Direct2D（`D2dBackend` 包住原 device/renderer/font provider/image cache，行为零变化）与
  GDI+（后备表面 + 双缓冲、路径/裁剪/虚线、图片与预算缓存、逐字符文字 + 选面链 + 嵌入字体 +
  `reset_document`）。
- C API：`ofd_backend`、`ofd_view_options.backend`、`OFD_E_BACKEND_UNAVAILABLE`、`ofd_view_backend()`、
  `OFD_EVENT_BACKEND_SELECTED`（每次 `open()` 内、`DOC_OPENED` 之前；`message` = `to_string(kind)`，
  `page_index` = -1；走既有 `emit` 与 held-report 顺序）。
- `OFDVIEW_BACKEND=gdiplus|direct2d` 仅在请求为 AUTO 时生效；AUTO 的解析结果在创建时固定，无运行时切换。
- 测试双跑：`ofdview_tests_direct2d` 与 `ofdview_tests_gdiplus` 两个 ctest 项跑同一个可执行文件；
  D2D 内部用例用 `TEST_REQUIRES_BACKEND(Direct2D, ...)` 标记，GDI+ 项以 `--skip-backend direct2d`
  跳过并打印跳过数。

**实现时才定下的细节（本文未写死，记录以免日后反复）**
1. `ofd_view_options.backend` 若是本版本不认识的枚举值，按 AUTO 处理：比新头文件旧的库不会因此拒绝
   宿主，公开头注释已写明。
2. `ofd_view_backend(nullptr)` 回答 `OFD_BACKEND_AUTO`：没有控件就没有后端可报，查询本身不失败，
   `AUTO` 是"没有东西可报"的默认答案而不是信号；活着的控件永远不回 AUTO，传入已销毁的句柄是未定义
   行为。公开头与 README 用同一句话写明这三件事。
3. 后端建不起来统一映射为 `OFD_E_BACKEND_UNAVAILABLE`（AUTO 两个都建不起来时也是它）；窗口、类注册、
   attach 失败仍是 `OFD_E_RENDER_FAILED`。内部以 `ofd::ui::BackendUnavailable` 区分两者。
4. `OFDVIEW_BACKEND` 在 API 层解析，`ViewOptions` 只携带解析后的 `backend_kind` +
   `allow_backend_fallback`，所以 `view.cpp` 不含任何后端策略。
5. §9 预估的"~45 个 D2D 内部用例"实测 51 个：`test_font_provider` 9、`test_render_path` 21、
   `test_render_text` 7、`test_image_cache` 5、`test_render_image` 3、`test_view` 5、`test_view_input` 1
   （`test_view_input` 里那个同样读 `D2dBackend` 的用例计划文本漏掉了）；加上新增的两个显式请求
   Direct2D 的用例，GDI+ 项共跳过 53 个。其中 `view_failed_paint_asks_for_another_frame` 被标记却
   不读任何 Direct2D 对象：它注入的失败不是设备丢失，而按 Task 3 的契约 GDI+ 的 `lost()` 对任何非零
   状态都回答 true，于是 GDI+ 下那一帧直接恢复、重试路径永远不走。这是 GDI+ 表达不出"永久失败"
   的结果，不是缺陷；代价是 GDI+ 项没有覆盖"永久失败仍重试一次"这条路径。
6. `OFD_EVENT_BACKEND_SELECTED` 追加在 `ofd_event_type` 尾部；`ofd_event.message` 除
   `OFD_EVENT_ERROR` 外也承载该事件的 backend 名（ABI 只增不改）。
7. 未提供 `ofd_view_set_backend()`，也没有运行时切换（§13.1）；永久故障由宿主销毁控件、按显式后端
   重建来处理（README 已写）。

**验收结果**：Direct2D 项 295/295 通过；GDI+ 项 242 通过、53 跳过，均绿。`view_auto_follows_the_environment`
钉住"`OFDVIEW_BACKEND` 只对 AUTO 生效"，所以两个条目各自的 AUTO 解析结果是被断言过的，而不是靠默认值。
