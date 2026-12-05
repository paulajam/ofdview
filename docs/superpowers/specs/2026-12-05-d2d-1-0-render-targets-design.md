# Direct2D 退回 1.0 渲染目标：工程不再依赖 D3D（设计）

## 1. 意图与原因

`ofdview_demo.exe` / `ofdview_tests.exe` 现在的静态导入表里有 `d3d11.dll`（唯一符号
`D3D11CreateDevice`），来源是 `src/render/d2d_device.cpp:44`：Direct2D 1.1 的"设备上下文"路线
要求先建 D3D11 设备，窗口再用 `IDXGIFactory2::CreateSwapChainForHwnd` 的 flip-model 交换链呈现
（`src/render/d2d_backend.cpp:172`）。导入表在进程启动时解析，与运行时选哪个后端无关；只有
`d3d11.dll` 缺失或被策略拦下时，才表现为启动即失败。

需求方明确：**工程自身不依赖 D3D 即可**，`d2d1.dll` 内部导入了什么不管。因此 D2D 后端退回 1.0 渲染
目标：窗口用 `ID2D1HwndRenderTarget`，导出用 `ID2D1WicBitmapRenderTarget`。工程代码里再无一处
D3D/DXGI 调用，`d3d11.dll`、`dxgi.dll` 也不再出现在两个 exe 的导入表里。

## 2. 目标 / 非目标 / 反目标

目标：

- `ofdview_demo.exe`、`ofdview_tests.exe` 的导入表不含 `d3d11.dll`、`dxgi.dll`（已有断言手段，进 CI）。
- 渲染语义不变：同一份 `DisplayList` 得到同样的几何、裁剪、字形、渐变、图片；导出仍是 premultiplied
  BGRA over white，报告的 DPI 不变。
- `Backend` 接口（`attach/detach/resize/paint/lost/recover/reset_document/render_page`）不变，
  `src/view/view.cpp` 不改。
- `D2dRenderer` 的绘制逻辑一行不改（它的签名本来就只认 `ID2D1RenderTarget`）。
- 双后端测试全绿：`ctest` 的 `ofdview_tests_direct2d` 与 `ofdview_tests_gdiplus` 两项。

非目标：

- 不改 GDI+ 后端；不改公开 API/ABI；不新增后端选项。
- 不追求窗口像素与导出像素逐像素一致（窗口由 D2D 自选硬件或软件目标，导出固定软件光栅）。
- 不处理 `d2d1.dll` 自身对 D3D 的使用（需求方明确不管）。

反目标（技术上能跑也算失败）：

- 为了去掉 `d3d11` 导入而牺牲设备丢失恢复、DPI 或导出正确性。
- 用 `CreateSharedBitmap` 之类硬凑 1.0 的资源域，换来更差的确定性。
- demo 能跑，但测试要挑着跳过。

## 3. 约束

- `ID2D1HwndRenderTarget`、`ID2D1Factory::CreateWicBitmapRenderTarget` 都是 Win7+ 的 1.0 API；
  项目要求 Win10 1809+ 不变。
- 1.0 的设备相关资源（bitmap、brush、layer）只能被创建它的那个渲染目标使用（MS《Resources
  Overview》：`D2D1_RENDER_TARGET_TYPE_DEFAULT` 建出来的资源只属于该 target，除非 resource-compatible）。
  窗口 target 与 WIC target 是两个资源域 ⇒ 图片缓存必须按 target 各存一份 bitmap。
- 1.0 没有 `ID2D1Bitmap1::Map`，CPU 读回只能经 WIC（`IWICBitmap::Lock`）。
- 设备丢失在 1.0 只有一个信号：`EndDraw` 返回 `D2DERR_RECREATE_TARGET`；`DXGI_ERROR_DEVICE_*`
  随 `dxgi.h` 一起消失。
- 目标 DPI 一律 96：控件已经把 DPI 折进 page scale（`page.scale * dpi / 96`），窗口 target 设 96 DPI、
  像素尺寸 = 客户区像素，于是 1 DIP = 1 像素，`paint()` 的变换数学与现在完全相同。

## 4. 方案与取舍

- **A（选中）1.0 渲染目标**：一个 `ID2D1Factory`（外加 `IWICImagingFactory`）；窗口
  `ID2D1HwndRenderTarget`，导出 `ID2D1WicBitmapRenderTarget`。
  - 好：工程零 D3D/DXGI 符号；渲染器不改；设备丢失模型更简单（一个信号、一个 target）；导出从
    "TARGET 位图 → `CopyFromBitmap` → `CPU_READ` `Map`"三步变成"WIC 位图 + `Lock`"一步；图片缓存变成
    "解码一次 + 每个 target 一份 bitmap"。
  - 代价：窗口呈现交给 D2D 自管（不能选 present 模式）；窗口与导出的抗锯齿可能略有差异；导出走
    软件光栅，性能要重测。
- **B 全软件（窗口也画进 WIC 位图再 BitBlt）**：像素完全确定、窗口与导出一致；但每帧整屏 CPU 重绘
  加一次 blit，性能明显下降，而对"工程不依赖 D3D"没有任何额外收益。**排除**。
- **C 保留 D3D，只做延迟/动态加载**（`/DELAYLOAD:d3d11.dll` 或 `LoadLibrary`）：导入表里仍写着
  `d3d11.dll`（DELAYLOAD 只是改成按需解析），而且需求要的是"不依赖"，不是"晚点依赖"。**排除**。

## 5. 内部结构

### 5.1 `D2dFactory`（取代 `D2dDevice`）

`src/render/d2d_factory.{hpp,cpp}`：

- 持有 `ID2D1Factory`（`D2D1_FACTORY_TYPE_SINGLE_THREADED`）与 `IWICImagingFactory`
  （`CoCreateInstance(CLSID_WICImagingFactory)`）；负责一次性的
  `CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)`（从
  `d2d_device.cpp` 的 `initialise_com_once` 搬来）。
- `static D2dFactory create()`，失败抛 `RenderError("Direct2D factory creation failed (HRESULT 0x...)")`。
- 访问器 `factory()`、`wic()`。没有 `ID2D1Device` / `IDXGIDevice` / `ID3D11Device` 任何形态。
- 设备无关资源（geometry、stroke style）由它创建，可以跨 target 共用 —— 这是 1.0 允许的。

### 5.2 `D2dBackend`

状态：`std::unique_ptr<D2dFactory> factory_`、`ComPtr<ID2D1HwndRenderTarget> target_`、`fonts_`、
`images_`、`renderer_`、`hwnd_/width_/height_/dpi_`、两个测试缝。

**构造期就建齐一切可以失败的东西**（沿用今天的形状，不改成懒建）：`D2dBackend()` 依次建
`D2dFactory`、`FontProvider`、`ImageCache`、`D2dRenderer`，任一步失败抛 `RenderError`。于是
`render::create()` 的 try/catch 就能把"建不出来"翻成 GDI+ 回退（现状），无窗口的导出路
（`ofdview_api.cpp:331`、demo 的 `--export-png`）也照旧能工作——它们不需要 `attach()`。

- `attach(hwnd, w, h, dpi)`：记下 hwnd/尺寸/DPI；`w > 0 && h > 0` 时
  `CreateHwndRenderTarget`，属性为
  `RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, PixelFormat(B8G8R8A8_UNORM, ALPHA_MODE_IGNORE), 96, 96, USAGE_NONE, FEATURE_LEVEL_DEFAULT)`
  \+ `HwndRenderTargetProperties(hwnd, SizeU(w, h), PRESENT_OPTIONS_NONE)`。空客户区不是失败。
- `resize`：记下尺寸/DPI；target 存在且尺寸变了就 `Resize(SizeU(w, h))`；
  `D2DERR_RECREATE_TARGET` → 返回 true（交给 `lost()`/`recover()`），其它失败 → false（下次 resize
  再试）。target 不存在 → true。
- `paint`：没有 target 且尺寸有效 → 先建；`images_->set_target(target_.Get())`；`BeginDraw` →
  `Clear(background)` → 每页 `SetTransform(Translation(x, y))` +
  `renderer_->draw(*page.list, target_.Get(), page.scale * dpi_scale())` → `SetTransform(Identity)` →
  `EndDraw`。返回 `EndDraw` 的 HRESULT（`SUCCEEDED` → 0）。**没有 `Present()`**：`EndDraw` 自己呈现，
  也自己报告丢失。
- `lost(status)`：`status == D2DERR_RECREATE_TARGET`。`backend.hpp` 里关于
  `DXGI_STATUS_OCCLUDED` / `DXGI_ERROR_*` 的契约文字同步删除。
- `recover()`：释放 target、`images_->clear_target()`（bitmap 属于旧 target 的域）；**保留** `factory_`
  与 `fonts_`（DirectWrite 资源与 target 无关，嵌入字体不必重新注册）；有窗口且尺寸有效就重建 target。
  失败不留半个 target（target 为空，下一次 paint 报 `E_FAIL`）。
  `recover()` 现在唯一会失败的一步就是建 target，所以"重建失败"的测试缝改成让它失败
  （见下方测试缝）。
- `detach()`：释放 target 与图片 bitmap，保留 factory/fonts。
- `reset_document()`：先把 `renderer_` 放掉（它抓着 `fonts_` 的裸指针），再
  `fonts_ = std::make_unique<FontProvider>()`（嵌入字体注册只能靠释放 provider 清掉），然后
  `images_->clear()`、重建 `renderer_`；target 与 factory 保留。构造顺序仍是
  fonts → images → renderer，`renderer_` 最先释放。
- `render_page(list, scale, dpi, out, error)`：`wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA,
  WICBitmapCacheOnLoad, &bitmap)` → `factory->CreateWicBitmapRenderTarget(bitmap, props)`
  （同一像素格式 + PREMULTIPLIED、96/96、`USAGE_NONE`、`FEATURE_LEVEL_DEFAULT`；该方法要求
  minLevel 必须是 DEFAULT）→ `BeginDraw` / `Clear(white)` / `renderer_->draw(list, target, scale)` /
  `EndDraw` → `bitmap->Lock(whole, WICBitmapLockRead, &lock)` 取 `GetStride` / `GetDataPointer`，
  逐行拷进 `out->pixels`（`out->stride = width * 4`）→ 结束。`images_->set_target(target)` 在 `BeginDraw`
  前做，`images_->clear_target()` 放在 scope guard 里，导出结束即丢掉该 target 的 bitmap。渲染器与
  字体/图片对象复用，不重建。
- 测试缝（两个，各有真实主体）：
  - `has_surface_for_testing()` → `target_for_testing() != nullptr`；`device_for_testing()` →
    `target_for_testing()`（`ID2D1HwndRenderTarget*`）。
  - `set_rebuild_failure_for_testing(bool)` 保留原义：让 `FontProvider` 构造失败。它覆盖
    "`reset_document()` 失败要抛"与"`create()` 建不出 D2D 后端 → AUTO 回退 GDI+"两条路径。
  - 新增 `set_target_failure_for_testing(bool)`：让下一次建窗口 target
    （`CreateHwndRenderTarget`，`attach()`/`paint()`/`recover()` 都要经过）失败。它覆盖
    "`recover()` 失败后没有东西可画"——1.0 下 recover 唯一会失败的一步。

### 5.3 `ImageCache`

**缓存同一时刻只服务一个 target**（而不是按 target 指针各存一份）：

- `Entry`：`ComPtr<IWICBitmap> pixels`（解码一次，32bppPBGRA，必要时已把纸白 key 成透明）、
  `std::size_t bytes`、LRU 迭代器、`ComPtr<ID2D1Bitmap> bitmap`（属于 `current_target_`）。
- `void set_target(ID2D1RenderTarget* target)`：与 `current_target_` 不同就丢掉**所有** `ID2D1Bitmap`
  （解码缓存留着），再记下新 target；`nullptr` 等于关掉图片绘制。
- `ID2D1Bitmap* get(resource_id, encoded, white_is_transparent = false)`：签名不变。`current_target_`
  为空 → 返回 nullptr；命中且该条目已有 bitmap → 返回；否则
  `current_target_->CreateBitmapFromWicBitmap(pixels.Get(), props{96dpi, PBGRA}, &bitmap)`。解码里"读回
  像素把纸白 key 成透明"的分支写进 `IWICBitmap`（`CreateBitmapFromMemory` 或 `Lock` 写入），不再依赖
  `target->CreateBitmap(..., pixels)`。
- `clear_target()`（丢 bitmap）、`clear()`（`reset_document` 用：解码缓存一起丢）、`used_bytes()` 语义
  不变（按解码像素计）。
- 为什么不用 `unordered_map<ID2D1RenderTarget*, ...>`：target 指针一旦被回收，旧 bitmap 会被当成新
  target 的而画上去，D2D 回 `D2DERR_WRONG_RESOURCE_DOMAIN`，整页 throw（正是当初 1.1 重写要解决的问题）。
  "同一时刻一个 target"让这种配对在类型上就不存在：谁要画图，谁先 `set_target()`，忘不了也配不错。
  代价是导出之后的第一帧要重新上传一次图片 bitmap（用户手势级别的事件，可接受）。
- 调用方义务：`D2dBackend::paint` 在 `BeginDraw` 前 `set_target(target_.Get())`；`render_page` 在
  建好 WIC target 后 `set_target(target)`，离开时 `clear_target()`（scope guard）；`tests/pixel.cpp`
  的 harness 每次 `render_display_list()` 同样 `set_target` 后画。**`D2dRenderer` 不用改**：它调用的
  `images_->get(...)` 签名不变。

### 5.4 `FontProvider` / `D2dRenderer`

- `FontProvider()`：构造函数不再收 `D2dDevice&`（原来只用 `dev.factory() != nullptr` 做前置检查，
  实际建的是自己的 `IDWriteFactory5`）。`font_provider.hpp` 去掉 `#include "render/d2d_device.hpp"`。
- `D2dRenderer(ID2D1Factory& factory, FontProvider* = nullptr, ImageCache* = nullptr)`；
  `draw(list, target, scale)` 签名不变，内部把 `target` 传给 `images_->get(...)`。其余一行不改。

## 6. 文件结构

```
src/render/d2d_device.{hpp,cpp}      删除（被 d2d_factory 取代）
src/render/d2d_factory.{hpp,cpp}     新增：ID2D1Factory + IWICImagingFactory + COM once
src/render/d2d_backend.{hpp,cpp}     重写表面/呈现/恢复/导出（474 行 → 约 330 行）
src/render/image_cache.{hpp,cpp}     改为"解码缓存 + 每 target 一份 bitmap"
src/render/font_provider.{hpp,cpp}   构造函数去掉 device
src/render/d2d_renderer.{hpp,cpp}    构造参数改 factory；draw 把 target 传给图片
src/render/backend.hpp               lost()/paint() 注释去掉 DXGI 说法
src/render/backend.cpp               create_direct2d 只 make_unique<D2dBackend>()（工厂在构造函数里建）
CMakeLists.txt                       去掉 d3d11 dxgi；源文件列表换 d2d_factory.cpp；注释改写
tests/pixel.{hpp,cpp}                画进 WIC target 取图（与导出同一条路径）
tests/test_render_path.cpp           device 用例 → factory 用例；丢掉 DXGI 断言
tests/test_backend.cpp               D2dBackend(D2dFactory)；lost() 只认 D2DERR_RECREATE_TARGET
tests/test_view.cpp                  device_for_testing() → target_for_testing()
tests/test_font_provider.cpp         FontProvider()
tests/test_image_cache.cpp           ImageCache(*factory)；新增 set_target 换 target 丢 bitmap 的用例
tests/test_render_image.cpp          ImageCache(render_factory())
tests/test_render_text.cpp           构造参数跟着改（FontProvider()）
tests/test_view_input.cpp            has_surface_for_testing() 的空客户区断言（编译期发现即可）
tests/test_no_d3d_imports.cpp        新增：解析自身（及同目录 demo）的 PE 导入目录
README.md                            依赖/后端/性能段落修订
docs/.../2026-12-03-ofd-viewer-design.md   D2D 路线描述加修订说明
```

## 7. 行为映射表

| 方面 | 现在 | 改后 |
|---|---|---|
| 窗口表面 | DXGI flip 链后台缓冲 + `ID2D1Bitmap1` target | `ID2D1HwndRenderTarget`（像素尺寸 = 客户区，96 DPI） |
| 呈现 | `Present(1, 0)`；`DXGI_STATUS_OCCLUDED` 算成功 | `EndDraw()` 呈现；没有 present 调用 |
| 像素格式 | B8G8R8A8 UNORM / IGNORE | 同 |
| 设备丢失 | `D2DERR_RECREATE_TARGET` / `DXGI_ERROR_DEVICE_REMOVED` / `RESET` | 仅 `D2DERR_RECREATE_TARGET` |
| `recover()` | 新 D3D 设备 + 交换链 + FontProvider + ImageCache | 新 Hwnd target；丢图片 bitmap；**保留** factory 与字体 |
| 导出 | context 的 TARGET 位图 → `CopyFromBitmap` → `CPU_READ` `Map` | `IWICBitmap` + `CreateWicBitmapRenderTarget` → `IWICBitmap::Lock` 逐行拷 |
| 图片资源 | 一个设备域，解码后长期复用 | 解码一次；bitmap 属于当前 target，`set_target` 换 target 即丢（target 亡亦然） |
| 文字/路径/渐变/裁剪/图层 | 不变 | 不变（`D2dRenderer` 绘制逻辑零改动） |
| 导入表 | `d2d1.dll dwrite.dll d3d11.dll gdiplus.dll ...` | 同，但**无 `d3d11.dll` / `dxgi.dll`** |

## 8. 测试策略

- **导入表回归（新增，本次的关键守卫）**：`tests/test_no_d3d_imports.cpp` 读取
  `GetModuleFileNameW(nullptr)` 那个 exe 的 PE 导入目录（`IMAGE_DIRECTORY_ENTRY_IMPORT` →
  `IMAGE_IMPORT_DESCRIPTOR.Name`），断言里面没有 `d3d11.dll` / `dxgi.dll` / `d3d12.dll`；同目录存在
  `ofdview_demo.exe` 时检查它。纯 Win32 文件解析，不依赖 dumpbin。
- **双后端仍全绿**：`ctest` 的 direct2d / gdiplus 两项都要过；`TEST_REQUIRES_BACKEND(Direct2D, ...)`
  机制不变。
- **导出路径即像素测试路径**：`tests/pixel.*` 改画进 WIC target，于是 `test_render_path` /
  `test_render_text` / `test_render_image` 的像素断言测的就是导出用的那条软件光栅路径（以前测的是
  与导出共享设备的 context）。
- 新增/改写用例：
  - `render_factory_creates`：factory 与 WIC factory 都非空；重复 create 不炸。
  - `image_cache_switches_target`：同一 cache、两个 WIC target；`set_target(a)` 取到 bitmap，
    `set_target(b)` 后同一资源得到**另一个** `ID2D1Bitmap*`（且能画在 b 上），`set_target(a)` 回来的
    bitmap 与最初那个不同（旧 bitmap 已随切换丢弃）；`set_target(nullptr)` 时 `get()` 返回 nullptr。
  - `reset_document_rebuilds_the_renderer`：`reset_document()` 之后仍能 `render_page()`（渲染器不再指向
    已释放的 `FontProvider`）；测试缝打开时 `reset_document()` 抛。
  - `backend_failed_recover_leaves_nothing_to_paint_on`：`set_target_failure_for_testing(true)` 后
    `recover()`，下一次 `paint()` 返回失败（`E_FAIL`），`target_for_testing() == nullptr`。
  - `backend_lost_is_only_recreate_target`：`D2DERR_RECREATE_TARGET` → true；`S_OK`、`E_FAIL`、
    写死的 `0x887A0005`（原 `DXGI_ERROR_DEVICE_REMOVED`）→ false。
  - `backend_recover_keeps_the_fonts`：recover 前后 `FontProvider*` 相同（新契约），target 指针变了。
  - `render_page_export_is_bgra_over_white`：`stride == width * 4`，alpha 通道为 255。
- 不测：窗口（硬件）与导出（软件）逐像素一致；`d2d1.dll` 自己的依赖。

## 9. 风险与已定对策

| 风险 | 对策 |
|---|---|
| 1.0 资源不能跨 target，图片画到导出 target 上会被拒 | 缓存同一时刻只服务一个 target（`set_target`），换 target 即丢 bitmap；`test_image_cache` 用两个 target 直接覆盖 |
| 软件光栅导出比现在的 GPU 路径慢 | 先量：`--export-png` 跑 `fapiao.ofd` 20 次，实测写回 README；D2D 导出若慢于 GDI+ 的约 104ms，就如实写，不设性能门槛 |
| 窗口 target 的 AA 与导出不同 | 接受（README 已说明不同后端不保证逐像素一致）；需要确定性像素的宿主可选 GDI+；"强制软件窗口 target"列入留给实现者 |
| `Resize` 失败被误当成 resize 错误 | 只把 `D2DERR_RECREATE_TARGET` 当"交给 lost/recover"，其余仍返回 false 下次再试 |
| 窗口在 target 存活期间被宿主销毁 | `detach()` 先释放 target 再清 hwnd；析构走同一路径（沿用现有顺序约束） |
| recover 保留 FontProvider 后旧测试假设失效 | 新契约写进 `d2d_backend.hpp` 与设计文档；改 `test_view` 断言；`reset_document()` 仍重建 provider 与 renderer |
| "重建失败"的测试缝失去主体（recover 不再建 provider） | 缝拆成两个：`set_rebuild_failure_for_testing`（provider，管 `reset_document` / create 回退）与新增的 `set_target_failure_for_testing`（窗口 target，管 recover 失败） |
| `reset_document()` 重建 provider 让 `renderer_` 悬空 | `reset_document()` 按 renderer → fonts 的顺序放、再按 fonts → images → renderer 的顺序建，写进 §5.2 并有专门用例 |
| 嵌入字体被反复注册导致内存增长 | 不变：`add_embedded_font` 按 (family, size) 去重，且 recover 不再重建 provider，重复更少 |
| 去掉 `dxgi.h` 后丢失断言的取值无来源 | `lost()` 只认 `D2DERR_RECREATE_TARGET`；原 DXGI 值写死成整数并注明来源，断言 false |

## 10. 构建者复核提出的问题（已定）

复核者按"读设计、读现有代码、不许问作者"的方式过了一遍，确认 1.0 迁移本身可按此实现（渲染器确实只用
`ID2D1RenderTarget`；`DXGI_FORMAT_B8G8R8A8_UNORM` 来自 `dxgiformats.h` 的枚举，不需要链 `dxgi.lib`；
`CMakeLists.txt` 去掉 `d3d11 dxgi` 即够），并提出三处必须由作者定的地方：

1. **`recover()` 还有失败路径吗？** 有——建窗口 target 可以失败。测试缝拆成两个（§5.2）：provider 一个、
   target 一个，各覆盖真实的路径，不删覆盖。
2. **factory / provider / cache / renderer 谁在什么时候建？** 仍在 `D2dBackend` 构造函数里建（今天的样子），
   于是 `create()` 能把失败翻成回退，无窗口的导出路照旧可用；`attach()` 只建 target。
3. **`release_target()` 靠调用方记得调，还是让生命周期自己保证？** 改成后者：缓存同一时刻只服务一个
   target，`set_target()` 是唯一入口（§5.3），指针回收不再可能配错；代价是导出后第一帧重传图片 bitmap。

## 11. 留给实现者

- 窗口 target 是否要一个 `D2D1_RENDER_TARGET_TYPE_SOFTWARE` 的可选开关（当前固定 DEFAULT）。
- `IWICBitmap` 用 `WICBitmapCacheOnLoad` 还是 `WICBitmapNoCache`（前者是 MS 示例用法；`Lock` 行为
  不稳再调）。
- `paint()` 里 `EndDraw` 失败后 target 的处置：留到 `recover()` 还是立刻放掉。
- `release_target` 用 scope guard 还是显式调用。
- D2D 软件光栅下像素测试的容差是否要从 ±2 微调。
- `set_target_failure_for_testing` 失败的是 `CreateHwndRenderTarget` 还是包一层 `make_target()` 都行，
  只要 `attach`/`paint`/`recover` 三条路径都经过它。

## 12. 验收

1. Release 构建后 `dumpbin /dependents` 两个 exe 都不再有 `d3d11.dll`、`dxgi.dll`；
   `ofdview_tests.exe` 里的导入表用例在 CI 上常驻。
2. `ctest --test-dir build -C Release --output-on-failure` 两项全绿。
3. `ofdview_demo.exe --backend direct2d <file.ofd>` 能开、翻页、缩放、导出 PNG；
   `--backend gdiplus` 行为不变。
4. README（Dependencies / Render backends / 性能）与
   `docs/superpowers/specs/2026-12-03-ofd-viewer-design.md` 的 D2D 描述同步；本设计文档一起提交。
5. 真样张（`fapiao.ofd`、Foxit 手册）在 direct2d 后端下人工比对，与改前一致。

## 13. 实现状态（2026-12-05）

已实现并验证：`D2dFactory` 取代 `D2dDevice`；窗口 `ID2D1HwndRenderTarget`、导出
`ID2D1WicBitmapRenderTarget`；`ImageCache` 解码一次 + `set_target` 换 target 丢 bitmap；渲染器只认
`ID2D1Factory` + `ID2D1RenderTarget`；`d3d11`/`dxgi` 从链接表消失；`tests/test_no_d3d_imports.cpp`
成了常驻守卫。

与设计的两处偏离（都记在实现记录里）：`make_wic_target` 返回一个带 `IWICBitmap` 的 `WicTarget`
结构体而不是裸 `ComPtr<ID2D1RenderTarget>`（target 写进那张位图，位图必须活得一样久）；`set_rebuild_failure_for_testing`
只覆盖 `reset_document()`，`create()` 侧的 AUTO 回退仍由既有的 probe 缝覆盖。

实测（Release，各 20 次，`--export-png fapiao.ofd`）：Direct2D 中位 159 ms，GDI+ 中位 107 ms；
两个 exe 的导入表都没有 `d3d11.dll` / `dxgi.dll` / `d3d12.dll`。

GDI+ 后端的一个既有不稳（本次一并修掉，与 Direct2D 无关）：`PrivateFontCollection::AddMemoryFont`
会返回 `Ok` 却让集合里没有任何 family —— 进程里已经放过同一张字面后大约是五次里一次，没放过的字面也
偶发。建在它上面的两处表现是：`gdiplus_glyph_indices_answer_with_the_run_s_own_file` 约 10-15% 挂 3 条
断言，以及同一 backend 连画两遍同一页偶尔掉墨（第一遍落回系统字体、第二遍注册成功换了字面）。

根因是"注册失败没有被记住"：旧代码在 `AddMemoryFont` 没拿到 family 时直接返回，下一帧再试，而 GDI+ 的
下一次可能就成功了，于是同一文档的文字在两帧之间换脸。修法三条，都在 GDI+ 后端：
1. `add_embedded` 内最多试 4 次（每次一个新 collection，因为空的不会再变），把偶发的静默失败压下去；
2. 无论成败都记录这次"决定"，拒绝之后再提供同一文件是 no-op（`gdiplus_fonts_a_refused_file_is_decided_once`
   盯这条，旧行为下该用例红）；
3. 断言"文件被 store 收下"的测试改为重试注册（`store_holding`，最多 32 次），并把注册用的文件重命名成
   GDI+ 没见过的字面，测试不再依赖 GDI+ 的硬币。

验证：整轮全量 30+10 次 0 失败（修前 20 次里 1-5 次）。
