# OFD 阅读控件（ofdview）设计文档

日期：2026-12-03
状态：待批准

## 1. 意图与原因

把"显示 OFD 版式文档"这件事做成一个**可嵌入的 Windows 控件**，交付给其他项目使用：
宿主程序调用一个 C API / C++ 包装类，得到一个子窗口，把 OFD 文件路径交给它，它就负责
解析、排版、渲染、滚动缩放。

原因（用户口述）：要自己的实现，尽量不依赖第三方（zlib、pugixml 已获批，其余自写）；当前只做 Windows。

## 2. 目标 / 非目标

### 目标（v1）
- 打开标准 OFD 包（ZIP 容器），列出页面，逐页/连续滚动浏览。
- 正确渲染三类内容对象：`TextObject`、`PathObject`、`ImageObject`，以及分组结构
  `PageBlock`/`Layer`、`ClipArea` 裁剪、`CTM` 变换。
- 资源解析：`PublicRes`/`DocumentRes` 中的 `Font`、`ColorSpace`、`DrawParam`、`MultiMedia`，
  支持嵌入字体子集。
- 视图交互：滚动、缩放（10%–800%）、适合宽度/整页、跳页、键盘翻页、高 DPI 清晰渲染。
- 事件回调（页面变化、打开完成、错误），离屏导出单页位图（给宿主导出/打印用）。

### 非目标（v1，明确不做）
- 文本选择/复制、搜索、批注、表单、签章校验、多媒体、3D。
- 编辑、保存、打印对话框（打印由宿主用导出位图自己做）。
- 竖排文本、复杂 OpenType 特性（连字/字距调整）、彩色字体。
- 非 Windows 平台。架构上不排斥，但 v1 不实现。
- 内置工具栏/菜单（控件只有画布；导航 UI 由宿主或 demo 提供）。

### 反目标（技术上能跑也算失败）
- 引入任何未被批准的外部依赖或需要分发的第三方 DLL（包括 Qt、miniz、FreeType、gtest）。zlib 与 pugixml 是唯一例外，且只静态编入。
- 视觉上"大概像"但文字位置/字号错位、印章偏移、公章缺失。
- 宿主崩溃被我们拖崩：解析畸形文件必须返回错误码，不能抛异常穿过 C API。

## 3. 约束

| 约束 | 值 |
|---|---|
| 语言 | C++20（`/std:c++20 /permissive-`） |
| 编译器 | MSVC（VS 2026，工具集 v145；v143 亦可） |
| 目标平台 | Windows 10 1809+ / Windows 11，x64 |
| 依赖 | C++ 标准库 + Windows SDK 10.0.26100（Win32、d2d1_1、dwrite_3、wic、windowscodecs）+ **zlib**（deflate/CRC32）+ **pugixml**（XML）。无其他第三方。 |
| 依赖获取 | git submodule（`third_party/zlib` @ v1.3.1、`third_party/pugixml` @ v1.14），两个库作为本工程自己的 STATIC 目标编译（不用 vcpkg、不用 `add_subdirectory`），CRT 跟随本工程（`/MD`） |
| 构建 | CMake ≥ 3.25，预设 `vs2026-x64`（生成器 `Visual Studio 18 2026`，x64） |
| 产物 | 静态库 `ofdview.lib` + 头文件（zlib/pugixml 已编入，宿主无需安装）；动态库后续再加 |
| 异常 | 内部可用异常；所有导出 C API 在边界 `try/catch` 并转错误码 |
| 线程 | 控件只在创建它的 UI 线程使用（不做异步解析） |
| 告警 | `/W4 /WX`（第三方 SDK 头文件路径例外） |
| 文本编码 | 内部 UTF-8；Win32 边界用 UTF-16 |
| 单位 | 解析层内部按 OFD 规范用毫米，排版层统一转 DIP（1DIP = 1/96 inch） |

## 4. 备选方案与取舍

**A. 全自研渲染（自带光栅化器 + 字体引擎 + 图像解码器）**
彻底无依赖，但字体解析（glyf/CFF + hinting）、JPEG/PNG 解码、抗锯齿光栅化都是几十人月级别，
且质量大概率不如系统实现。**排除**：与"能正确显示"的目标相冲突。

**B. 系统渲染能力 + zlib/pugixml + 自研 OFD 解析与排版（选中）**
- 使用：zlib（DEFLATE 与 CRC32）、pugixml（XML DOM）、Direct2D（矢量/位图/裁剪渲染）、DirectWrite（字形映射与字体回退）、WIC（JPEG/PNG 解码）。
- 自写：OFD 包结构、命名空间解析适配、OFD 模型、排版到显示列表、视图交互、控件。
- 取舍：zlib/pugixml 是两个成熟小库，比自写 inflate/XML 更可靠且测试成本更低；代价是引入了两个依赖（git submodule 固定版本、静态编入交付产物，宿主无需安装）。DirectWrite/WIC 是 Windows 组件，缺点同样是绑定 Windows，字体行为受系统字体集影响（用嵌入字体子集 + 回退链来兜）。工作量大约 5–7 周单人。

**C. 纯无界面库，宿主自己画（只输出显示列表）**
集成方必须自己实现渲染，落地成本高，"控件"名不副实。**排除**，但保留能力：
`ofd_view_render_to_bitmap()` 让宿主也能离屏取图。

选 B。**关键决定：把"渲染"与"排版"切开——排版产出平台无关的 `DisplayList`，D2D 只负责消费它。**
这样绝大多数逻辑（解析、坐标、颜色、裁剪）能在没有窗口和 GPU 的情况下被单元测试覆盖，
像素级测试只需要覆盖少量简单场景。

## 5. 分层与文件结构

```
include/ofdview/ofdview.h     导出 C API（稳定 ABI，不透明句柄）
include/ofdview/ofdview.hpp   C++ RAII 包装（ofd::View）
src/ofd/       平台无关：inflate(zlib 封装), zip, xml(pugixml 适配), model, package, content, color, layout, display_list
src/render/    Windows：d2d_device, d2d_renderer, font_provider, image_cache
src/view/      Windows：控件（窗口类、输入、滚动缩放、绘制调度）
src/api/       C API 实现（边界 try/catch、错误码、句柄生命周期）
demo/          Win32 宿主示例（工具栏 + 打开文件）
tests/         自研极简测试框架 + 测试 + 合成 OFD 夹具
```

依赖方向：`view → render → ofd`（`ofd` 不包含任何 Windows 头文件）。

## 6. 已定的做法

### 6.1 容器与编码
- ZIP：解析 EOCD → 中央目录 → 本地文件头；支持 `stored` 与 `deflate`；CRC32 校验；拒绝 ZIP64、
  拒绝条目数 > 65535 之外的多盘标记；条目名按 UTF-8 处理（GP bit 11）不做路径回溯（不从磁盘解包，
  只在内存中按名字取）。
- DEFLATE：zlib（`inflateInit2(-15)` 裸流 / `inflateInit` zlib 流），封装带上限保护与尾随垃圾检测
  （防解压炸弹：超过条目声明大小或绝对上限 512 MB 即失败）；CRC32 直接用 zlib。
- XML：pugixml（`parse_default` + `encoding_utf8`）。它不展开外部实体、天然不受 XXE 影响。
  上层加一层适配：`xmlns` 作用域解析、按 `(URI, 局部名)` 取节点、属性忽略前缀、非 UTF-8 声明拒绝；
  命名空间前缀任意；URI 接受 `http://www.ofdspec.org/2016`（GB/T 33190-2016）与
  `http://www.ofdspec.org`（OFD 1.0，Foxit 等旧生成器所写，末尾斜杠可有可无）。
  完全没有命名空间的元素不算 OFD（不做猜测）。

### 6.2 模型
- `Document.xml`：`CommonData`、`Pages/Page@BaseLoc`、`PageArea`、`PublicRes/DocumentRes` 引用。
- `Res` 文件：`Fonts/Font`（`ID`、`FontName`、`FamilyName`、`BaseLoc` 指向嵌入字体）、
  `ColorSpaces/ColorSpace`、`DrawParams/DrawParam`、`MultiMedias/MultiMedia`。
- `Content.xml`：`Layer` → `TextObject`/`PathObject`/`ImageObject`，外层可有 `PageBlock`；
  支持 `Boundary`、`CTM`、`LineWidth`、`StrokeColor`/`FillColor`、`Color`、`Font`、`Size`、
  `TextCode@X/Y/DeltaX/DeltaY`、`ImageObject@ResourceID/@Boundary`、`ClipArea`、`PathObject@Data`。
- **真实文件验证后补上的写法**（发票类文件实测，见 2026-12-04 的兼容性修正）：
  - 对象定位以 `Boundary` 的原点为基准：文字的 `TextCode@X/Y`、路径的路径数据坐标都是对象局部坐标，
    必须加上 `Boundary.x/y` 才落到页面上。
  - 路径数据可以写在 `<ofd:AbbreviatedData>` 子元素里，不只 `Data` 属性。
  - 颜色可以是子元素：`<ofd:FillColor Value="156 82 35" ColorSpace="5"/>`；分量按 8 位写出时（任一值 > 1）
    除 255 归一。
  - `DeltaX`/`DeltaY` 支持行程写法 `g <count> <value>`（value 重复 count 次）；`DeltaY` 逐字下移，
    用于密码区多行和竖排列标签（只有 `DeltaY` 没有 `DeltaX` 时，横向 advance 显式为 0）。
  - `Document.xml` 的 `TemplatePage` + 页面上的 `<ofd:Template TemplateID ZOrder>`：`Background`（含缺省）
    模板先于页面内容绘制；`Foreground` 不绘制。
  - `<ofd:Res BaseLoc="Res">` 参与解析 `MediaFile`/`Font@BaseLoc` 的相对目录。
  - **没有颜色的 `PathObject` 用默认黑色描边**：真实发票「大写金额」前的 ⊗ 符号就是一条
    只有几何和 `LineWidth`、没有任何 `FillColor`/`StrokeColor` 的路径；`Stroke="false"` 仍然优先。
  - **对象定位的顺序是 `page = Boundary + CTM(local)`**：`CTM` 只作用于对象自身的局部坐标，
    `Boundary` 的原点在变换之后再叠加。把 Boundary 也塞进 CTM 会让印章的环形文字离开圆弧。
  - **电子签章**：签名文件（`OFD.xml/ofd:Signatures`）里的 `StampAnnot` 给出页码与 `Boundary`，
    印章图形作为一整个小型 OFD 包（ZIP）嵌在 `SignedValue` 的 DER 里。取出来、当作独立页排版，
    再按 `Boundary` 缩放叠加到该页最上层；只画章、不验签（验签仍是非目标）。
  - **印章也可以是一张图片**：`SES_Seal` 的 `picture` 字段是一个 `SEQUENCE { 格式名, OCTET STRING }`，
    格式名可以是 `BMP`（`n.ofd` 写 PNG，`施工许可证.ofd` 写 8 位调色板 BMP）。取图时按各自的文件头
    定位并定界（PNG 到 `IEND`、JPEG 到 `FFD9`、BMP 按头部 `bfSize`，且校验保留位/DIB 头，
    免得把 DER 里偶然出现的 `BM` 当成图片）；图片按外框等比缩放叠加，尺寸取自适应。
  - **印章的"纸"要抠掉**：印章图片是盖在纸上的扫描件，纸不是章的一部分。自身没有 alpha 通道的图片
    （8 位位图、JPEG、扫描件）在解码时把接近白色的像素置为透明；自带 alpha 的图片（PNG）按原样绘制，
    否则章里的白字会变成洞。参考渲染（同源 PDF）的 1 位 `SMask` 恰好就是"非白"像素。
  - **`ofd:PageBlock` 可以出现在 `Layer` 里**：`CT_Layer` 继承 `CT_PageBlock`，两者都能再套 `PageBlock`。
    真实文件（`施工许可证.ofd`）把整页内容放在 `Layer > PageBlock > PageBlock > PageBlock` 里，
    所以取对象时必须向下递归容器，否则整页空白。`PageBlock` 在 schema 里没有 `Boundary`，
    位于 `Layer` 内部时只做分组、不产生裁剪。
  - **绘制参数带颜色**：`CT_DrawParam` 不只有 `LineWidth`/`DashPattern`，还有 `FillColor`/`StrokeColor`
    两个子元素和 `Relative`（指向基参数）。`draw_param_ref.ofd` 的印章把整个图层的红色写在
    `Layer@DrawParam` 指向的参数里，文字自己不带 `FillColor`——只读线宽就会把印章文字画成黑色。
    现在的取值顺序是：对象自己的颜色 → 对象 `DrawParam` 引用的参数 → 图层 `DrawParam` 指向的参数 →
    （路径）默认黑色描边；`Relative` 逐级向上找，最多 32 跳以免环。
  - **路径的填充色不随便继承**：`CT_Path` 的 `Fill` 默认是 `false`（`Stroke` 默认 `true`），所以
    没有写 `Fill="true"` 的路径只描边。印章的双圈就是这样的路径：如果把 `DrawParam` 的填充色借给它，
    整个圆环会被填成实心红饼。填充色只在路径自己写了 `Fill="true"` 时从参数继承；描边色总是继承，
    除非 `Stroke="false"`。
  - **`Res` 里每张表都可以重复**：`CT_Res` 是 `maxOccurs="unbounded"` 的 choice，生成器常常
    一张图一个 `MultiMedias`、一个字一个 `Fonts`。只读第一张表会丢掉后面所有条目
    （`施工许可证.ofd` 三张 `MultiMedias` 只读到一张）。
- 资源引用统一走 `ResId → 实体` 查表，缺失资源不是致命错误：文字退化为系统字体，图片跳过并计数告警。

### 6.3 排版与渲染
- 排版层把毫米坐标 + `CTM` 矩阵组合后转成 DIP，产出 `DisplayList`：
  `GlyphRunItem{字体请求, 字号, UTF-8 文本, 每个字符的 advance, 原点, 颜色}`、
  `PathItem{路径段, 填充规则, 填充色, 描边参数, 对象 CTM 矩阵}`、`ImageItem{图像索引, 目标矩形, 对象 CTM 矩阵}`、
  `ClipItem/ClipPopItem`。
- 字形映射放在渲染层（DirectWrite `GetGlyphs`）：字体选择顺序 = 嵌入字体（按 `FontName`/`FamilyName`
  + `BaseLoc` 从内存加载）→ 同名字体系统安装项 → 系统 CJK 回退。嵌入字体子集缺 `cmap` 时退回系统字体
  并把该页面标记为"字体降级"计数（通过统计回调暴露）。
- 颜色：`Gray`、`RGB`、`CMYK` 转 sRGB（CMYK 用朴素公式，不做 ICC）；`Alpha` 参与混合。
  颜色模型按写出来的分量个数判定（1 = Gray，3 = RGB，4 = CMYK）；`Res` 里的 `ColorSpace` 表
  v1 只解析不查用，不套用 ICC 描述文件。
- D2D：`ID2D1Factory1` + `ID2D1Device`（`D3D11CreateDevice`，硬件失败退 WARP）；
  窗口用 `IDXGIFactory2::CreateSwapChainForHwnd` 的 flip-model 交换链，再从后台缓冲建
  `ID2D1Bitmap1` 作为 `ID2D1DeviceContext` 的目标 —— 不用 `ID2D1HwndRenderTarget`。
  设备丢失（`D2DERR_RECREATE_TARGET` / `DXGI_ERROR_DEVICE_REMOVED` / `RESET`）时整组设备对象
  重建并重画一帧。离屏用同一个 context 上的 `D2D1_BITMAP_OPTIONS_TARGET` 位图，再复制到
  `CPU_READ` 位图读回，用于 `render_to_bitmap` 与像素测试 —— 不用 WIC 的位图渲染目标。
  > **2026-12-05 修订**：本节已作废。D2D 后端退回 1.0 渲染目标（窗口 `ID2D1HwndRenderTarget`、
  > 导出 `ID2D1WicBitmapRenderTarget`），工程不再链接或调用 D3D11/DXGI。见
  > `2026-12-05-d2d-1-0-render-targets-design.md`。
- 图像：WIC 解码到 `IWICFormatConverter → 32bppPBGRA`，按 `ResourceID` 缓存（LRU，上限 64 MB）。

### 6.4 控件与 API
- 控件是一个注册窗口类 `L"OfdViewControl"` 的普通子窗口：宿主 `CreateWindowExW` 或调
  `ofd_view_create(parent, ...)` 都可以；子窗口自行处理 `WM_PAINT/WM_SIZE/WM_MOUSEWHEEL/
  WM_KEYDOWN/WM_DPICHANGED/WM_DPICHANGED_AFTERPARENT`，不需要宿主转发消息。DPI 变化由系统发给
  子窗口自己的 `WM_DPICHANGED_AFTERPARENT` 送进来；宿主即使把 `WM_DPICHANGED` 转给控件，控件只取
  其中的 DPI，不会按其中的建议矩形移动自己（那个矩形是给宿主顶层窗口的）。
- 视图模型：页间连续竖直滚动 + 页间距 + 阴影/背景色；缩放锚点 = 鼠标位置（ctrl+滚轮）或视口中心
  （API 调用）；滚动位置按 DIP 保存。
- 公共 C API（不透明句柄，全部 `extern "C"`）：

```c
typedef struct ofd_view ofd_view;
typedef enum ofd_status { OFD_OK=0, OFD_E_INVALID_ARG, OFD_E_OPEN_FAILED, OFD_E_PARSE_FAILED,
                          OFD_E_UNSUPPORTED, OFD_E_NO_MEMORY, OFD_E_RENDER_FAILED } ofd_status;

ofd_status ofd_view_create(HWND parent, const ofd_view_options* opt, ofd_view** out);
void       ofd_view_destroy(ofd_view*);
HWND       ofd_view_hwnd(ofd_view*);
ofd_status ofd_view_open(ofd_view*, const wchar_t* utf16_path);
void       ofd_view_close(ofd_view*);
int        ofd_view_page_count(ofd_view*);
ofd_status ofd_view_go_to_page(ofd_view*, int index0);
int        ofd_view_current_page(ofd_view*);
void       ofd_view_set_zoom(ofd_view*, float zoom);      /* 1.0 == 100% */
float      ofd_view_zoom(ofd_view*);
ofd_status ofd_view_fit(ofd_view*, ofd_fit_mode mode);    /* WIDTH / PAGE / ACTUAL */
ofd_status ofd_view_render_to_bitmap(ofd_view*, int page0, float zoom,
                                     ofd_bitmap* out);   /* width/height/stride/dpi/pixels */
void       ofd_view_free_bitmap(ofd_bitmap*);
const char* ofd_view_last_error(ofd_view*);               /* UTF-8，下次调用前有效 */
ofd_status ofd_view_set_event_callback(ofd_view*, ofd_event_cb cb, void* user);
```

### 6.5 测试策略
- 测试框架：自写极简框架（宏 + 用例注册表），不引入 gtest/Catch2。
- 夹具：`tests/ofd_fixture` 提供测试期 OFD 打包器（ZIP writer 仅 `stored`），构造成分可编程的最小包；
  DEFLATE 用例用真实 zlib 输出的字节字面量验证封装参数正确。
- 分三层测试：解析/模型/排版（纯函数，无窗口）；渲染（WIC 位图目标 + 像素容差 + 场景断言）；
  控件（离屏位图 + 滚动/缩放不变量，不依赖真实窗口可见）。
- 像素比较容差：同机确定性渲染，允许每通道 ±2。

## 7. 留给实现者的空间

- 内部错误类型的具体组织（`std::error_code` 还是自定义异常层级）、日志形式。
- 页缓存策略细节（保留最近 N 页 `DisplayList`，N 与内存上限由实现定，默认 3 页 / 256 MB）。
- 渲染器内部是否用 `ID2D1DeviceContext` 的 `CommandList` 做每页缓存（性能优化，允许后置）。
- 滚动惯性、平滑缩放动画（v1 不做）。

## 8. 需要用户后续确认（不阻塞开工，按下面默认值推进）

1. **实际样张**：目前没有任何真实 OFD 文件。默认先按合成夹具 + 公开规范实现；拿到样张后跑一遍并修差异。
2. **“不依赖第三方”的边界**：已确认 zlib 与 pugixml 可用，其余仍不允许。
3. **控件是否内置工具栏**：默认为**不内置**，demo 里有工具栏示范集成。
4. **是否要 DLL 版**：默认先静态库。
