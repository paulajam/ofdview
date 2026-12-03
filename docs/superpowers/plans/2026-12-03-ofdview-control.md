# ofdview（OFD 阅读控件）实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 用 C++20 + Windows SDK 实现一个可嵌入的 OFD 文档显示控件（静态库 + C API + demo 宿主）。

**Architecture:** 三层。`src/ofd` 平台无关（ZIP/DEFLATE/XML/OFD 模型/排版 → 平台无关 `DisplayList`）；`src/render` 用 Direct2D/DirectWrite/WIC 消费 `DisplayList`；`src/view` 是 Win32 子窗口控件（滚动、缩放、绘制调度）。排版与渲染分离，使绝大部分逻辑可在无窗口环境下测试。

**Tech Stack:** C++20、MSVC v145（VS 2026）、Windows SDK 10.0.26100、CMake、Direct2D 1.1、DirectWrite 3、WIC；零第三方依赖。

**Spec:** `docs/superpowers/specs/2026-12-03-ofd-viewer-design.md`

## Global Constraints

- 语言/编译：C++20，`/std:c++20 /permissive- /W4 /WX`，MSVC 工具集 v145（v143 亦可）。
- 依赖白名单：C++ 标准库 + Windows SDK（Win32、`d2d1_1.h`、`dwrite_3.h`、`wincodec.h`）。**禁止**任何第三方库（含源码 vendor）。
- 平台：Windows 10 1809+ / Windows 11，x64。`src/ofd` 下任何文件**不得** include Windows 头文件。
- 单位：解析层用毫米（OFD 规范单位），排版层乘 `96.0f/25.4f` 转 DIP；渲染层只认 DIP。
- 文本编码：内部 UTF-8（`std::string`），Win32 边界 UTF-16（`std::wstring`/`wchar_t*`）。
- 错误：`src/ofd`、`src/render` 内部抛异常（`std::runtime_error` 派生）；导出 C API 一律在边界 `try/catch(...)` 转 `ofd_status`，异常绝不过 C 边界。
- 线程：控件仅限创建它的 UI 线程；不启动线程、不做异步。
- COM：全部用 `Microsoft::WRL::ComPtr`（SDK 自带 `<wrl/client.h>`），禁止裸 `Release()`。
- 提交粒度：每个 Task 一次提交，信息格式 `feat:` / `test:` / `build:` / `fix:`。
- 构建命令（全文统一）：
  ```bash
  cmake -S . -B build -G "Visual Studio 18 2026" -A x64
  cmake --build build --config Debug --parallel
  ctest --test-dir build -C Debug --output-on-failure
  ```
  单测筛选：`./build/Debug/ofdview_tests.exe --filter <子串>`。

## Review Focus

以下五类输入/条件最容易在"能跑通"之后伤到真正用控件的人；每条都由指定 Task 的测试钉住。

1. **`TextCode` 的 `DeltaX` 数量少于文本字符数，或完全缺失** — 期望：缺的部分用字体度量补齐，文字不重叠、不塌缩、不乱码（Task 8）。
2. **CMYK / 灰度颜色、`ColorSpace` 引用缺失或数值越界（>1 或负数）** — 期望：钳制到 `[0,1]` 并渲染出肉眼正确的颜色，不崩、不黑块（Task 8、9）。
3. **旋转/镜像 `CTM`（页面 90/180/270 旋转、负缩放）** — 期望：文字与路径跟随变换、位置正确、不出现反向文字（Task 9）。
4. **畸形或恶意 ZIP（zip 炸弹、截断文件、条目数异常、重复名、`../` 路径）** — 期望：返回错误码，不 OOM、不写盘、不越界读（Task 3）。
5. **高 DPI 与 DPI 变化（150%/200%、跨显示器移动）** — 期望：文字清晰不模糊、页面尺寸与滚动位置一致（Task 13）。

---

### Task 1: 项目骨架、构建与测试框架

**Files:**
- Create: `CMakeLists.txt`, `.gitignore`, `tests/test_framework.hpp`, `tests/main.cpp`, `tests/test_smoke.cpp`, `README.md`

**Interfaces:**
- Consumes: 无。
- Produces: `ofd::test::Registry`（`TEST(name)` 宏注册用例，`RUN_ALL(filter)` 执行，`CHECK/REQUIRE` 断言），测试可执行文件 `ofdview_tests` 支持 `--filter`；CMake 目标 `ofdview`（STATIC，`CXX_STANDARD 20`，`/W4 /WX`）与 `ofdview_tests`。

- [ ] **Step 1: 写 CMake 骨架与失败测试**

`tests/test_framework.hpp` 提供 `TEST(case_name)`、`CHECK(expr)`、`REQUIRE(expr)`、`CHECK_EQ(a,b)`；`tests/main.cpp` 解析 `--filter` 并 `return ofd::test::run_all(filter)`；`tests/test_smoke.cpp`：

```cpp
TEST(core_smoke_ok) { CHECK_EQ(1 + 1, 2); }
```

`CMakeLists.txt`：`project(ofdview LANGUAGES CXX)`，`add_library(ofdview STATIC src/ofd/placeholder.cpp)`，先建 `src/ofd/placeholder.cpp`（内容 `namespace ofd { const char* version() { return "0.1"; } }`），`enable_testing()` + `add_test(NAME ofdview_tests COMMAND ofdview_tests)`，`/W4 /WX /permissive-` 只加给自己目标，SDK 头走系统路径。

- [ ] **Step 2: 配置并构建，确认链接成功**

Run: `cmake -S . -B build -G "Visual Studio 18 2026" -A x64 && cmake --build build --config Debug --parallel`
Expected: 构建成功，产出 `build/Debug/ofdview.lib` 与 `build/Debug/ofdview_tests.exe`。

- [ ] **Step 3: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: `1/1 Test #1: ofdview_tests ... Passed`。

- [ ] **Step 4: 验证筛选参数生效**

Run: `./build/Debug/ofdview_tests.exe --filter nomatch`
Expected: 输出 `0 tests, 0 failures`，退出码 0。

- [ ] **Step 5: 提交**

```bash
git add CMakeLists.txt .gitignore tests src README.md
git commit -m "build: cmake skeleton with self-contained test harness"
```

---

### Task 2: DEFLATE 解压（stored / 固定霍夫曼 / 动态霍夫曼）

**Files:**
- Create: `src/ofd/inflate.hpp`, `src/ofd/inflate.cpp`, `tests/test_inflate.cpp`
- Modify: `CMakeLists.txt:1`（加入新源文件）

**Interfaces:**
- Consumes: Task 1 的构建与测试框架。
- Produces:
  ```cpp
  namespace ofd {
  struct InflateError : std::runtime_error { using std::runtime_error::runtime_error; };
  inline constexpr std::size_t kInflateMaxOutput = 512ull * 1024 * 1024;
  std::vector<std::byte> inflate_raw(std::span<const std::byte> in, std::size_t expected_size = 0);
  std::vector<std::byte> inflate_zlib(std::span<const std::byte> in, std::size_t size_hint = 0);
  }
  ```
  `expected_size != 0` 时输出必须恰好等于该长度，否则抛 `InflateError`。

- [ ] **Step 1: 写失败测试**

`tests/test_inflate.cpp`（字节向量为一次性生成的真实 DEFLATE 流）：

```cpp
TEST(inflate_stored_block) {
  const std::uint8_t in[]{0x01,0x03,0x00,0xfc,0xff,'O','F','D'};
  auto out = ofd::inflate_raw(as_bytes(in));
  CHECK_EQ(std::string((const char*)out.data(), out.size()), std::string("OFD"));
}
TEST(inflate_fixed_huffman) {
  const std::uint8_t in[]{0xcb,0x48,0xcd,0xc9,0xc9,0x57,0xc8,0x40,0x27,0x01};
  auto out = ofd::inflate_raw(as_bytes(in));
  CHECK_EQ(std::string((const char*)out.data(), out.size()), std::string("hello hello hello hello"));
}
TEST(inflate_dynamic_huffman) {
  auto out = ofd::inflate_raw(as_bytes(kDynamicSample));
  CHECK_EQ(std::string((const char*)out.data(), out.size()),
           std::string("<ofd:PageArea><PhysicalBox>0 0 210 297</PhysicalBox></ofd:PageArea>"));
}
TEST(inflate_zlib_wrapper_checks_adler) { /* 0x78,0x9c,... "hello" -> 解出 "hello"；改末字节 adler -> REQUIRE_THROWS InflateError */ }
TEST(inflate_truncated_throws) { /* 去掉最后 3 字节 -> REQUIRE_THROWS InflateError */ }
TEST(inflate_expected_size_mismatch_throws) { /* expected_size=5 但数据是 4 字节 -> throws */ }
TEST(inflate_rejects_output_over_limit) { /* kInflateMaxOutput 由参数注入版本测试，见实现签名 */ }
```

`kDynamicSample` = `{0xb3,0xc9,0x4f,0x4b,0xb1,0x0a,0x48,0x4c,0x4f,0x75,0x2c,0x4a,0x4d,0xb4,0xb3,0x09,0xc8,0xa8,0x2c,0xce,0x4c,0x4e,0xcc,0x71,0xca,0xaf,0xb0,0x33,0x50,0x30,0x50,0x30,0x32,0x04,0x62,0x4b,0x73,0x1b,0x7d,0x64,0x09,0x1b,0x7d,0x14,0x4d,0x00}`。
zlib 样例 `hello`：`{0x78,0x9c,0xcb,0x48,0xcd,0xc9,0xc9,0x07,0x00,0x06,0x2c,0x02,0x15}`。

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter inflate`
Expected: 编译失败（`inflate_raw` 未声明）。

- [ ] **Step 3: 实现 `inflate_raw` / `inflate_zlib`**

实现完整 RFC 1951 解码：位读取器（LSB-first）、块类型 0/1/2、固定与动态霍夫曼表（`Canonical Huffman` 用计数+偏移建表，勿用逐位查表）、长度/距离扩展表、窗口回填（32 KiB）。`inflate_zlib` 跳过 2 字节头（校验 `CM==8`、`(CMF<<8|FLG)%31==0`、无预置字典），尾部校验 Adler-32。超限、非法码、距离越界、提前结束一律抛 `InflateError`。附加内部签名 `inflate_raw_limited(std::span<const std::byte>, std::size_t expected_size, std::size_t limit)` 供上限测试使用，`kInflateMaxOutput` 作为默认上限。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `inflate_*` 通过。

- [ ] **Step 5: 提交**

```bash
git add src/ofd/inflate.hpp src/ofd/inflate.cpp tests/test_inflate.cpp CMakeLists.txt
git commit -m "feat: self-contained DEFLATE/zlib inflate"
```

---

### Task 3: CRC32 与 ZIP 读取（含加固）

**Files:**
- Create: `src/ofd/zip.hpp`, `src/ofd/zip.cpp`, `tests/ofd_fixture.hpp`, `tests/ofd_fixture.cpp`, `tests/test_zip.cpp`, `tests/test_crc32.cpp`
- Modify: `CMakeLists.txt:1`

**Interfaces:**
- Consumes: `inflate_raw`、`inflate_zlib`。
- Produces:
  ```cpp
  namespace ofd {
  struct ZipError : std::runtime_error { using std::runtime_error::runtime_error; };
  struct ZipEntry { std::string name; std::uint32_t crc32; std::uint64_t compressed_size;
                   std::uint64_t uncompressed_size; std::uint64_t local_offset; std::uint16_t method; };
  std::uint32_t crc32(std::span<const std::byte> data);
  class ZipArchive {
  public:
    static ZipArchive open(std::span<const std::byte> bytes);
    const std::vector<ZipEntry>& entries() const noexcept;
    const ZipEntry* find(std::string_view name) const noexcept;
    std::vector<std::byte> extract(const ZipEntry& e) const;
  };
  }
  ```
  以及测试期打包器：
  ```cpp
  namespace ofd::test {
  class ZipWriter {
  public:
    void add(std::string name, std::string_view data);   // stored
    std::vector<std::byte> finish();
  };
  }
  ```
  `ofd::test::as_bytes(std::span<T,N>)` 辅助转换。

- [ ] **Step 1: 写 CRC32 失败测试**

`tests/test_crc32.cpp`：`CHECK_EQ(ofd::crc32(as_bytes("123456789")), 0xCBF43926u)`；空输入为 `0`；`static_assert` 表在编译期生成。

- [ ] **Step 2: 写 ZIP 失败测试**

`tests/test_zip.cpp`：
```cpp
TEST(zip_roundtrip_two_entries)   // ZipWriter 写两个文件 -> open -> entries().size()==2，extract 内容一致
TEST(zip_find_and_extract_deflated) // 手工构造 method=8 条目（用 Task 2 的 0xcb.. 流），extract 得到原文
TEST(zip_single_entry_shared_header)  // name 完全相同、crc 不同 -> find() 取第一个
TEST(zip_rejects_no_eocd)          // 随机 64 字节 -> REQUIRE_THROWS ZipError
TEST(zip_rejects_truncated_local_header) // 截断 -> throws
TEST(zip_rejects_crc_mismatch)     // 篡改数据字节 -> throws
TEST(zip_rejects_bomb_over_limit)  // 条目声明 uncompressed 600MB -> throws（不分配）
TEST(zip_rejects_name_with_parent_dir) // "../x.xml" 名 -> throws
TEST(zip_rejects_zip64_marker)     // EOCD 计数 0xFFFF -> throws
```
其中 `zip_single_entry_shared_header` 是 Review Focus 4 的一项：**重复名取首个，不重复解压**。

- [ ] **Step 3: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter zip`
Expected: 编译失败。

- [ ] **Step 4: 实现 ZipArchive / ZipWriter**

EOCD 从尾部向前扫（最多 64 KiB），读中央目录数、偏移、大小；逐条目读取中央目录项（签名 `0x02014b50`）。`extract` 按 `local_offset` 读本地头，跳过 `name_len + extra_len`，`method==0` 直接切片，`method==8` 走 `inflate_raw`，校验长度与 CRC32。所有偏移/长度在读取前做边界检查。`uncompressed_size > kInflateMaxOutput` 或 `entries().size() > 65535` 抛错。`ZipWriter` 只需 `stored`（本地头 + 数据 + 中央目录 + EOCD），用于夹具。

- [ ] **Step 5: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `zip_*`、`crc32` 通过。

- [ ] **Step 6: 提交**

```bash
git add src/ofd/zip.* tests/ofd_fixture.* tests/test_zip.cpp tests/test_crc32.cpp CMakeLists.txt
git commit -m "feat: zip archive reader with hardening, plus test-time zip writer"
```

---

### Task 4: XML 解析器（DOM-lite，无 DTD）

**Files:**
- Create: `src/ofd/xml.hpp`, `src/ofd/xml.cpp`, `tests/test_xml.cpp`
- Modify: `CMakeLists.txt:1`

**Interfaces:**
- Consumes: 无。
- Produces:
  ```cpp
  namespace ofd::xml {
  struct ParseError : std::runtime_error { using std::runtime_error::runtime_error; };
  struct Node {
    std::string name;   // 原文 "ofd:PageArea"
    std::string local;  // "PageArea"
    std::string ns;     // 解析后的命名空间 URI（无声明则空）
    std::vector<std::pair<std::string, std::string>> attrs; // key 为局部名
    std::string text;   // 直接子文本（已解码实体，UTF-8）
    std::vector<Node> children;
  };
  inline constexpr std::string_view kOfdNs = "http://www.ofdspec.org/2016";
  Node parse(std::string_view utf8);
  std::optional<std::string_view> attr(const Node& n, std::string_view local) noexcept;
  const Node* child(const Node& n, std::string_view ns, std::string_view local) noexcept;
  std::vector<const Node*> children(const Node& n, std::string_view ns, std::string_view local);
  }
  ```

- [ ] **Step 1: 写失败测试**

```cpp
TEST(xml_parses_nested_with_namespace)
TEST(xml_any_prefix_matches_ofd_ns)      // <a:Page xmlns:a="http://www.ofdspec.org/2016"/> 的 local=="Page", ns==kOfdNs
TEST(xml_decodes_entities_and_charref)   // &amp; &lt; &quot; &#x4E2D; -> "&<\"" 与 U+4E2D
TEST(xml_cdata_and_comments)
TEST(xml_self_closing_and_attributes)
TEST(xml_utf8_bom_accepted)
TEST(xml_rejects_mismatched_close_tag)
TEST(xml_rejects_dtd_and_external_entity) // <!DOCTYPE ...> -> throws ParseError
TEST(xml_rejects_unclosed_element)
```
`xml_any_prefix_matches_ofd_ns` 钉住"真实文件前缀不一定是 `ofd:`"这一常见失败点。

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter xml`
Expected: 编译失败。

- [ ] **Step 3: 实现解析器**

递归下降；维护 `xmlns` 作用域栈；元素名 `prefix:local` 拆解后查 URI；属性值实体解码；文本节点合并并 trim 前后空白（OFD 文本对象不使用 `xml:space="preserve"` 之外语义，`preserve` 时保留）；CDATA 原样拼接。输入非 UTF-8 时的 `<?xml encoding=...?>` 仅接受 `UTF-8`/`utf-8`，其他抛 `ParseError`。深度上限 256，防止恶意嵌套爆栈。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `xml_*` 通过。

- [ ] **Step 5: 提交**

```bash
git add src/ofd/xml.* tests/test_xml.cpp CMakeLists.txt
git commit -m "feat: minimal namespace-aware xml parser"
```

---

### Task 5: OFD 包打开、文档与页列表

**Files:**
- Create: `src/ofd/package.hpp`, `src/ofd/package.cpp`, `src/ofd/types.hpp`, `tests/test_package.cpp`
- Modify: `CMakeLists.txt:1`

**Interfaces:**
- Consumes: `ZipArchive`、`xml::parse`。
- Produces:
  ```cpp
  namespace ofd {
  struct BBox { float x{0}, y{0}, w{0}, h{0}; };
  struct Matrix { float a{1}, b{0}, c{0}, d{1}, e{0}, f{0}; }; // OFD 顺序 a b c d e f
  struct PageInfo { std::string id; std::string base_loc; float width_mm{0}, height_mm{0}; };
  struct PackageError : std::runtime_error { using std::runtime_error::runtime_error; };
  class Package {
  public:
    static Package open_file(const std::filesystem::path& path);
    static Package open_bytes(std::vector<std::byte> bytes);
    const std::vector<PageInfo>& pages() const noexcept;
    const xml::Node& document() const noexcept;
    const xml::Node* public_res_xml() const noexcept;   // 可能为 nullptr
    const xml::Node* page_content_xml(std::size_t page0) const;
    std::vector<std::byte> read_entry(std::string_view name) const; // 支持 "Doc_0/Pages/Page_0/Content.xml"
  };
  }
  ```
  `open_*` 只解析 `OFD.xml` + `Document.xml`（页列表、`PageArea` 尺寸），不解析页面内容。

- [ ] **Step 1: 写夹具辅助与失败测试**

`tests/ofd_fixture.cpp` 增加 `make_minimal_ofd(int page_count, float w_mm, float h_mm) -> std::vector<std::byte>`（`OFD.xml` + `Doc_0/Document.xml` + 每页 `Doc_0/Pages/Page_N/Content.xml`）。
`tests/test_package.cpp`：
```cpp
TEST(package_open_minimal_three_pages)     // pages().size()==3，id 为 "1","2","3"（合成夹具约定）
TEST(package_reads_page_area_size)         // width_mm==210, height_mm==297
TEST(package_reads_page_content)           // page_content_xml(1) 非空，根节点 local=="Page"
TEST(package_entry_name_is_case_insensitive_lookup) // "doc_0/document.xml" 也能找到
TEST(package_rejects_missing_ofd_xml)      // throws PackageError
TEST(package_rejects_missing_document)     // throws
TEST(package_rejects_page_without_baseloc) // throws
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter package`
Expected: 编译失败。

- [ ] **Step 3: 实现 Package**

`OFD.xml` → `ofd:OFD/ofd:DocBody`，取首个（多文档包 v1 只取第一个 `DocBody`，其余计数告警）；`DocRoot` + `Document.xml`；`Document/ofd:Pages/ofd:Page` 属性 `ID`、`BaseLoc`；`CommonData/ofd:PageArea/ofd:PhysicalBox` 解析为宽高（按 `x0 y0 x1 y1` 格式，宽=`x1-x0`）。`base_loc` 相对目录 = `DocRoot` 所在目录。所有条目名查找走大小写不敏感比较（ZIP 规范允许任意大小写，OFD 实现间不一致）。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `package_*` 通过。

- [ ] **Step 5: 提交**

```bash
git add src/ofd/package.* src/ofd/types.hpp tests/test_package.cpp tests/ofd_fixture.cpp CMakeLists.txt
git commit -m "feat: ofd package, document and page list parsing"
```

---

### Task 6: 资源解析（PublicRes / DocumentRes）

**Files:**
- Create: `src/ofd/resources.hpp`, `src/ofd/resources.cpp`, `tests/test_resources.cpp`
- Modify: `CMakeLists.txt:1`, `tests/ofd_fixture.cpp`

**Interfaces:**
- Consumes: `Package`、`xml`。
- Produces:
  ```cpp
  namespace ofd {
  enum class ColorSpaceType { Gray, Rgb, Cmyk };
  struct FontRes { std::string id, font_name, family_name, base_loc; };
  struct ColorSpaceRes { std::string id; ColorSpaceType type{ColorSpaceType::Gray}; int bits{8}; };
  struct DrawParamRes { std::string id; float line_width_mm{0.353f}; std::string dash_pattern; };
  struct MultimediaRes { std::string id, media_file; };
  struct ResourceSet {
    std::unordered_map<std::string, FontRes> fonts;
    std::unordered_map<std::string, ColorSpaceRes> color_spaces;
    std::unordered_map<std::string, DrawParamRes> draw_params;
    std::unordered_map<std::string, MultimediaRes> multimedias;
    const FontRes* font(std::string_view id) const noexcept;
    const ColorSpaceRes* color_space(std::string_view id) const noexcept;
    const MultimediaRes* multimedia(std::string_view id) const noexcept;
  };
  ResourceSet parse_resources(const xml::Node& res_root); // 接受 ofd:Res 根
  ResourceSet load_resources(const Package& pkg);         // PublicRes + DocumentRes 合并，DocumentRes 优先
  }
  ```

- [ ] **Step 1: 写失败测试**

```cpp
TEST(resources_parse_fonts_with_embedded_file)
TEST(resources_parse_colorspace_gray_rgb_cmyk)
TEST(resources_parse_drawparam_and_multimedia)
TEST(resources_document_overrides_public)
TEST(resources_missing_public_res_is_empty)   // 无 PublicRes -> 空表，不抛
TEST(resources_unknown_props_tolerated)       // 多余子元素/未知属性 -> 忽略
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter resources`
Expected: 编译失败。

- [ ] **Step 3: 实现解析**

`Res` 根下按 `Fonts/Font`、`ColorSpaces/ColorSpace`（`Type` 取 `Gray|RGB|CMYK`，忽略大小写）、`DrawParams/DrawParam`（`LineWidth`）、`MultiMedias/MultiMedia`（`MediaFile`）遍历。`Font` 的 `BaseLoc` 是相对该 Res 文件所在目录的路径。缺失 `ID` 的条目跳过。数值解析失败用默认值并计数（不抛）。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `resources_*` 通过。

- [ ] **Step 5: 提交**

```bash
git add src/ofd/resources.* tests/test_resources.cpp tests/ofd_fixture.cpp CMakeLists.txt
git commit -m "feat: ofd resource parsing with document/public merge"
```

---

### Task 7: Content.xml → 内容对象模型

**Files:**
- Create: `src/ofd/content.hpp`, `src/ofd/content.cpp`, `tests/test_content.cpp`
- Modify: `CMakeLists.txt:1`, `tests/ofd_fixture.cpp`

**Interfaces:**
- Consumes: `xml`、`types.hpp`（`BBox`、`Matrix`）。
- Produces:
  ```cpp
  namespace ofd {
  struct Color { enum class Kind { Gray, Rgb, Cmyk } kind{Kind::Rgb}; float c[4]{0,0,0,0}; float alpha{1.0f}; };
  struct TextCode { std::string text; float x{0}, y{0}; std::vector<float> delta_x_mm; };
  struct TextObject { std::string id, font_id; float size_mm{3.5f}; Color fill; int alpha{255};
                      std::optional<Matrix> ctm; std::vector<TextCode> codes; };
  struct PathObject { std::string id, data; float line_width_mm{0.353f};
                      std::optional<Color> stroke, fill; std::string dash_pattern;
                      bool join_round{false}, cap_round{false}; std::optional<Matrix> ctm; };
  struct ImageObject { std::string id, resource_id; BBox boundary; std::optional<Matrix> ctm; };
  using ContentObject = std::variant<TextObject, PathObject, ImageObject>;
  struct Layer { std::vector<ContentObject> objects; };
  struct PageBlock { BBox boundary; std::vector<Layer> layers; };
  struct PageContent { float width_mm{0}, height_mm{0}; std::optional<Color> background;
                       std::vector<Layer> layers; };
  struct ContentError : std::runtime_error { using std::runtime_error::runtime_error; };
  PageContent parse_content(const xml::Node& content_root);
  }
  ```
  v1 约定：`PageBlock` 的 `Boundary` 作裁剪矩形（转成 `Layer` 上隐式裁剪，见 Task 9），`PageBlock` 不单独建类型对外暴露。

- [ ] **Step 1: 写失败测试**

```cpp
TEST(content_parses_text_object)          // Font/Size/TextCode X Y 与文本
TEST(content_text_deltax_list_parsed)     // DeltaX "1.2 3.4" -> delta_x_mm.size()==2
TEST(content_parses_multiple_textcodes)   // 两个 TextCode 各自独立
TEST(content_parses_path_object_data)     // Data 原样保留，LineWidth、StrokeColor
TEST(content_parses_image_object)
TEST(content_parses_nested_pageblock_layers)
TEST(content_resolves_drawparam_reference) // LineWidth 缺失时用 DrawParamID 对应的宽度（需传入 ResourceSet）
TEST(content_rejects_wrong_root)          // 根不是 ofd:Page -> throws
TEST(content_tolerates_unknown_objects)   // ofd:CompositeObject 等 -> 忽略且不影响其余对象
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter content`
Expected: 编译失败。

- [ ] **Step 3: 实现解析**

按 `Layer` 递归遍历子元素；`Boundary`/`CTM` 属性为空格分隔数字（`Boundary` 4 个，`CTM` 6 个），个数不符时忽略该项并计数。颜色属性支持 `#RRGGBB`、`#RGB`、OFD 的 `r g b` / `c m y k` 空格分隔形式；解析失败退默认黑。`parse_content` 增加重载 `parse_content(const xml::Node&, const ResourceSet&)` 以解析 `DrawParamID`。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `content_*` 通过。

- [ ] **Step 5: 提交**

```bash
git add src/ofd/content.* tests/test_content.cpp tests/ofd_fixture.cpp CMakeLists.txt
git commit -m "feat: content.xml object model"
```

---

### Task 8: 颜色转换、单位与文字排版（→ DisplayList）

**Files:**
- Create: `src/ofd/display_list.hpp`, `src/ofd/color.hpp`, `src/ofd/color.cpp`, `src/ofd/units.hpp`, `src/ofd/layout.hpp`, `src/ofd/layout.cpp`, `tests/test_color.cpp`, `tests/test_layout_text.cpp`
- Modify: `CMakeLists.txt:1`

**Interfaces:**
- Consumes: `PageContent`、`ResourceSet`、`PageInfo`。
- Produces:
  ```cpp
  namespace ofd {
  inline constexpr float kDipPerMm = 96.0f / 25.4f;
  std::uint32_t to_bgra(const Color& c);            // 0xAARRGGBB，分量钳制到 [0,1]
  struct GlyphRunItem {
    std::string font_family; bool bold{false}, italic{false}; int embedded_font{-1};
    float size_dip{0};
    std::string utf8;
    std::vector<float> advances_dip;   // 每字符 advance；可为空（交给字体度量）
    float origin_x{0}, origin_y{0};
    std::uint32_t color_bgra{0xFF000000};
  };
  struct ImageRequest { std::string resource_id; };       // Task 12 填充字节
  struct EmbeddedFont { std::string family_name; std::vector<std::byte> bytes; };
  struct DisplayList {
    float width_dip{0}, height_dip{0};
    std::vector<std::variant<GlyphRunItem, struct PathItem, struct ImageItem,
                             struct ClipItem, struct ClipPopItem>> items;
    std::vector<ImageRequest> images;
    std::vector<EmbeddedFont> embedded_fonts;
    int degraded_font_count{0};
  };
  struct LayoutInput { const PageContent* content; const PageInfo* page; const ResourceSet* res;
                       std::function<std::vector<std::byte>(std::string_view)> fetch_entry; };
  DisplayList layout_page(const LayoutInput& in);
  }
  ```
  `PathItem`：`{std::vector<PathSeg> segs; bool even_odd{false}; std::optional<std::uint32_t> fill; std::optional<std::uint32_t> stroke; float stroke_width_dip; std::vector<float> dash; bool round_join{false}, round_cap{false};}`。

- [ ] **Step 1: 写颜色失败测试**

```cpp
TEST(color_rgb_to_bgra)        // {1,0,0} -> 0xFF0000FF
TEST(color_cmyk_to_bgra)       // {0,1,1,0} -> 红
TEST(color_gray_to_bgra)       // 0.5 -> 约 0xFF808080（±1）
TEST(color_alpha_applied)      // alpha 0.5 -> A==128
TEST(color_clamps_out_of_range) // {-1e9, 5, 0} 不溢出、结果在 0..255
```

- [ ] **Step 2: 写文字排版失败测试**

```cpp
TEST(layout_text_single_code_origin_and_size)     // 原点 = (X,Y)*kDipPerMm，size_dip = size_mm*kDipPerMm
TEST(layout_text_deltax_produces_advances)        // DeltaX "2 3" -> advances_dip 两个值（*kDipPerMm）
TEST(layout_text_missing_deltax_yields_empty_advances)
TEST(layout_text_short_deltax_padded)             // 3 字符仅 1 个 DeltaX -> advances_dip.size()==3，后两个 0（Review Focus 1）
TEST(layout_text_ctm_translates_origin)
TEST(layout_text_ctm_scales_size)                 // 0.5 缩放 -> size_dip 减半
TEST(layout_text_multiple_codes_concatenate)      // 同 TextObject 的两个 TextCode 产生两个 GlyphRunItem
TEST(layout_color_clamped_in_item)                // 越界 CMYK -> 合法颜色且不崩（Review Focus 2）
```

- [ ] **Step 3: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter layout_text`
Expected: 编译失败。

- [ ] **Step 4: 实现**

颜色：`Gray → (v,v,v)`；`CMYK → r=1-min(1,c+k)`（朴素公式），`Alpha` 乘到 A 通道。`layout_page`：维护 `Matrix` 栈（根为单位阵，`PageBlock`/`Layer`/对象 `CTM` 依次相乘）；对象 `CTM` 的平移/缩放作用到原点与 `size_dip`（旋转留给渲染层用矩阵，v1 仅在 `GlyphRunItem` 之外记录，见 Task 9 的 `transform` 字段）。文字：对每个 `TextCode` 生成一个 `GlyphRunItem`，`advances_dip` 长度补齐到按 UTF-8 字符数（用 `advance*DeltaX`，缺省 0 表示交给字体度量）。`Alpha` 属性（0–255）与颜色 `alpha` 相乘。缺失字体资源时 `font_family` 留空并 `++degraded_font_count`。

- [ ] **Step 5: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: `color_*`、`layout_text_*` 通过。

- [ ] **Step 6: 提交**

```bash
git add src/ofd/display_list.hpp src/ofd/color.* src/ofd/units.hpp src/ofd/layout.* tests/test_color.cpp tests/test_layout_text.cpp CMakeLists.txt
git commit -m "feat: color conversion and text layout into display list"
```

---

### Task 9: 路径、图像、裁剪与变换排版

**Files:**
- Modify: `src/ofd/display_list.hpp`, `src/ofd/layout.cpp`
- Create: `src/ofd/path_data.hpp`, `src/ofd/path_data.cpp`, `tests/test_path_data.cpp`, `tests/test_layout_geometry.cpp`
- Modify: `CMakeLists.txt:1`

**Interfaces:**
- Consumes: Task 8 全部。
- Produces:
  ```cpp
  namespace ofd {
  struct PathSeg { enum class Kind { MoveTo, LineTo, CubicTo, Close } kind; float x[6]{}; };
  std::vector<PathSeg> parse_path_data(std::string_view data); // OFD Data 语法见下
  }
  ```
  并扩展 `GlyphRunItem` 增加 `float transform[6]`（默认单位阵）、`ImageItem{int image_index; float dest_x, dest_y, dest_w, dest_h;}`、`ClipItem{std::vector<PathSeg> segs; bool even_odd;}`。

- [ ] **Step 1: 写路径数据失败测试**

OFD `Data` 语法为"操作符 + 参数序列"，如 `M 10 20 L 30 40 C 1 2 3 4 5 6 Z`、`B`（闭合+三次贝塞尔简写）、`H/V`、`A`（圆弧，v1 转三次贝塞尔近似）。
```cpp
TEST(path_data_move_line_close)
TEST(path_data_cubic_chain)
TEST(path_data_arc_approximated)
TEST(path_data_ignores_unknown_operator)
TEST(path_data_rejects_odd_parameter_count)
```

- [ ] **Step 2: 写几何排版失败测试**

```cpp
TEST(layout_path_object_uses_line_width_and_colors)
TEST(layout_path_fill_and_stroke_both)
TEST(layout_image_object_uses_boundary_and_resource)
TEST(layout_clip_from_pageblock_boundary)       // 产生 ClipItem ... ClipPopItem 成对
TEST(layout_ctm_rotation_180_flips_origin)      // Review Focus 3
TEST(layout_ctm_negative_scale_recorded)        // transform[0]<0
TEST(layout_objects_keep_source_order)          // items 顺序与 XML 一致
```

- [ ] **Step 3: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter path_data` 与 `--filter layout_`
Expected: 编译失败。

- [ ] **Step 4: 实现**

`parse_path_data` 逐 token：数字与操作符分离，操作符决定消耗参数个数，`M` 之后隐式 `L`（符合 SVG/OFD 惯例），`Z` 后面允许直接接新子路径。`B` 展开为 `C x y 1 2 3 4 5 6` 之类的六参数（按 OFD 规范：`B x1 y1 x2 y2 x3 y3` → `C`）。`A` 用标准端点参数 → 中心参数 → 三次贝塞尔分段（每段 ≤ 90°）。排版：`CTM` 累积矩阵与原对象矩阵写入 `transform`；`ImageObject` 的 `boundary` 与 `CTM` 组成目标矩形；`PageBlock.Boundary` 生成 `ClipItem` 对。

- [ ] **Step 5: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `path_data_*`、`layout_*` 通过。

- [ ] **Step 6: 提交**

```bash
git add src/ofd/path_data.* src/ofd/display_list.hpp src/ofd/layout.cpp tests/test_path_data.cpp tests/test_layout_geometry.cpp CMakeLists.txt
git commit -m "feat: path/image/clip layout and OFD path data parsing"
```

---

### Task 10: Direct2D 设备与渲染器骨架（路径渲染 + 像素测试）

**Files:**
- Create: `src/render/d2d_device.hpp`, `src/render/d2d_device.cpp`, `src/render/d2d_renderer.hpp`, `src/render/d2d_renderer.cpp`, `tests/pixel.hpp`, `tests/pixel.cpp`, `tests/test_render_path.cpp`
- Modify: `CMakeLists.txt:1`（`ofdview` 链接 `d2d1 dwrite windowscodecs ole32`）

**Interfaces:**
- Consumes: `DisplayList`、`PathItem`。
- Produces:
  ```cpp
  namespace ofd::render {
  class D2dDevice {
  public:
    static D2dDevice create();                      // 硬件失败自动 WARP
    ID2D1Factory1* factory() const noexcept;
    ID2D1DeviceContext* context() const noexcept;
    void end_draw() noexcept;
  };
  class D2dRenderer {
  public:
    explicit D2dRenderer(D2dDevice& dev);
    void draw(const ofd::DisplayList& list, ID2D1RenderTarget* target,
              float scale = 1.0f);                  // 单位：目标像素/DIP
  };
  }
  ```
  测试辅助（`tests/pixel.hpp`）：
  ```cpp
  struct Bitmap { int w{0}, h{0}; std::vector<std::uint8_t> px; // PBGRA 每像素 4 字节
                  const std::uint8_t* at(int x, int y) const; };
  Bitmap render_display_list(const ofd::DisplayList& list, float scale); // WIC 位图目标，白底
  int count_pixels_near(const Bitmap& b, std::uint8_t r, std::uint8_t g, std::uint8_t bl, int tol);
  ```

- [ ] **Step 1: 写失败测试**

```cpp
TEST(render_device_creates)                 // D2dDevice::create() 不抛，context() 非空
TEST(render_filled_rect_center_pixel)       // 100x100 画布，红色矩形 (10,10,50,50) DIP -> 中心像素红
TEST(render_outside_clip_is_white)
TEST(render_stroke_width_one_pixel_line)
TEST(render_even_odd_fill_rule)
TEST(render_dash_pattern_produces_gaps)     // 沿一条横线采样，出现红/白交替
TEST(render_scale_2x_doubles_geometry)      // scale=2 时矩形像素范围约翻倍（±2）
TEST(render_empty_display_list_is_blank)
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter render_`
Expected: 编译失败。

- [ ] **Step 3: 实现**

`D2dDevice`：`D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1))` → `D2D1CreateDevice(IDXGIDevice)`，`D3D11CreateDevice` 失败时加 `D3D11_CREATE_DEVICE_DEBUG`？不——失败时改用 `D2D1CreateFactory` + `ID2D1HwndRenderTarget` 路径由 Task 13 处理；本任务 `D2dDevice` 硬件失败即用 `D3D_DRIVER_TYPE_WARP` 重试。`D2dRenderer::draw`：`target->BeginDraw()` 由调用方负责？**不**——`draw` 内部 `BeginDraw/EndDraw`，`EndDraw` 返回 `D2DERR_RECREATE_TARGET` 时抛 `RenderError`（定义于 `d2d_renderer.hpp`）。`PathItem` → `ID2D1PathGeometry`（`Open`/`BeginFigure`/`AddLine`/`AddBezier`/`EndFigure(CLOSED)`）+ `ID2D1StrokeStyle`（dash、cap、join）；`transform` 用 `SetTransform`。`ClipItem/ClipPopItem` 用 `PushAxisAlignedClip`？不对——用 `PushLayer` + `ID2D1GeometryMask` 支持任意路径裁剪。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `render_*`（路径部分）通过；在同机上重复运行结果稳定（容差 ±2/通道）。

- [ ] **Step 5: 提交**

```bash
git add src/render tests/pixel.* tests/test_render_path.cpp CMakeLists.txt
git commit -m "feat: direct2d device and path renderer with pixel tests"
```

---

### Task 11: 字体提供者与文字渲染（嵌入字体 + 回退链）

**Files:**
- Create: `src/render/font_provider.hpp`, `src/render/font_provider.cpp`, `tests/test_font_provider.cpp`, `tests/test_render_text.cpp`
- Modify: `src/render/d2d_renderer.cpp`, `CMakeLists.txt:1`

**Interfaces:**
- Consumes: `GlyphRunItem`、`EmbeddedFont`、`D2dDevice`。
- Produces:
  ```cpp
  namespace ofd::render {
  struct FontChoice { std::string family; bool used_embedded{false}; bool fallback{false}; };
  class FontProvider {
  public:
    explicit FontProvider(D2dDevice& dev);
    void add_embedded_font(std::string family_name, std::span<const std::byte> ttf); // 内部 IDWriteInMemoryFontFileLoader
    FontChoice choose(std::string_view family, bool bold, bool italic) const;
    IDWriteFontCollection* collection_for(std::string_view family) const noexcept;  // 可能为系统集合
    int degraded_count() const noexcept;
  };
  struct TextExtents { float advance_dip{0}, ascent_dip{0}, descent_dip{0}, em_dip{0}; };
  TextExtents measure_text(FontProvider&, const GlyphRunItem&);
  }
  ```
  `D2dRenderer` 增加构造函数参数 `FontProvider*`，把 `GlyphRunItem` 画出来；`degraded_count()` 在字形映射失败时递增。

- [ ] **Step 1: 写失败测试**

```cpp
TEST(font_provider_loads_embedded_ttf_from_memory)  // 读 %WINDIR%\Fonts\segoeui.ttf 字节 -> add_embedded_font -> choose 返回 used_embedded
TEST(font_provider_falls_back_to_system_family)     // family="Segoe UI" 未嵌入 -> fallback==false（系统直命中）
TEST(font_provider_unknown_family_marks_fallback)   // family="NoSuchFontXYZ" -> fallback==true 且不抛
TEST(font_provider_embedded_without_cmap_degrades)  // 用合成的无 cmap 子集 -> 不抛、degraded_count()>0、仍返回可用字体（Review Focus 6）
TEST(font_provider_missing_font_file_keeps_going)   // 文件不存在 -> 不抛
TEST(render_text_draws_glyphs)                      // "WWW" 渲染后有非白像素
TEST(render_text_advances_respected)                // 给 advances_dip [0,20,0]，第二个字形 x 偏移约 +20*scale
TEST(render_text_size_scales_height)                // size_dip 翻倍 -> 覆盖高度约翻倍（±3px）
```
无 cmap 的子集夹具：`tests/ofd_fixture.cpp` 生成一个最小 TTF（`head/maxp/hhea/hmtx/loca/glyf` 表，无 `cmap`），供 `font_provider_embedded_without_cmap_degrades` 使用。

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter "font_provider|render_text"`
Expected: 编译失败。

- [ ] **Step 3: 实现**

`IDWriteFactory5` + `IDWriteFontSetBuilder1::AddFontFile` + `IDWriteFactory5::CreateFontCollectionFromFontSet`；嵌入字体按 `family_name` 建立小集合。`choose`：嵌入集合命中 → 系统集合按 family 找 → `IDWriteFontFallback`（`IDWriteFactory2::GetSystemFontFallback`）→ 最后回退 `Segoe UI`。字形映射用 `IDWriteTextLayout`/`IDWriteTextAnalyzer::GetGlyphs`，先跑 `MapCharacters` 前处理。`advances_dip` 非空时用 `SetGlyphPlacements` 或直接 `DrawGlyphRun` 自算位置；为空时用 `GetGlyphs` 的 advance 累加。`IDWriteRenderingParams` 设 `D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE`（保证与像素测试一致）。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `font_provider_*`、`render_text_*` 通过。

- [ ] **Step 5: 提交**

```bash
git add src/render/font_provider.* src/render/d2d_renderer.cpp tests/test_font_provider.cpp tests/test_render_text.cpp CMakeLists.txt
git commit -m "feat: font provider with embedded fonts and fallback chain"
```

---

### Task 12: 图像渲染（WIC 解码 + LRU 缓存）

**Files:**
- Create: `src/render/image_cache.hpp`, `src/render/image_cache.cpp`, `tests/test_image_cache.cpp`, `tests/test_render_image.cpp`
- Modify: `src/render/d2d_renderer.cpp`, `tests/ofd_fixture.cpp`, `CMakeLists.txt:1`

**Interfaces:**
- Consumes: `EmbeddedFont` 同级的 `DisplayList::images`（`ImageRequest{resource_id, bytes}` —— Task 12 把 `ImageRequest` 扩展为携带已取出的字节）、`D2dDevice`。
- Produces:
  ```cpp
  namespace ofd::render {
  class ImageCache {
  public:
    ImageCache(D2dDevice& dev, std::size_t budget_bytes = 64u * 1024 * 1024);
    ID2D1Bitmap* get(std::string_view resource_id, std::span<const std::byte> encoded);
    std::size_t used_bytes() const noexcept;
  };
  }
  ```

- [ ] **Step 1: 写失败测试**

`tests/ofd_fixture.cpp` 增加 `encode_png_red_4x4()`（用 WIC 编码器生成，仅测试期使用）与 `encode_jpeg_red_8x8()`。
```cpp
TEST(image_cache_decodes_png)
TEST(image_cache_decodes_jpeg)
TEST(image_cache_hits_do_not_redecode)   // 同 id 调两次，第二次不新增 used_bytes
TEST(image_cache_evicts_over_budget)    // budget 设 1 字节 -> used_bytes() 不超预算
TEST(image_cache_invalid_bytes_returns_null)
TEST(render_image_placed_at_boundary)   // 红色 4x4 PNG 放到 (10,10,40,40) -> 中心像素红，边界外白
TEST(render_image_respects_ctm_rotation)
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter "image_cache|render_image"`
Expected: 编译失败。

- [ ] **Step 3: 实现**

`IWICImagingFactory`（`CoInitializeEx` 由 `D2dDevice` 负责一次）→ `CreateDecoderFromStream`（`SHCreateMemStream`）→ `IWICFormatConverter` 到 `GUID_WICPixelFormat32bppPBGRA` → `context->CreateBitmapFromWicBitmap`。LRU 用 `std::list<std::string>` + `unordered_map`；`used_bytes` 按 `w*h*4` 计。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `image_*`、`render_image_*` 通过。

- [ ] **Step 5: 提交**

```bash
git add src/render/image_cache.* src/render/d2d_renderer.cpp tests/test_image_cache.cpp tests/test_render_image.cpp tests/ofd_fixture.cpp CMakeLists.txt
git commit -m "feat: wic image decoding with lru cache and image rendering"
```

---

### Task 13: Win32 控件外壳（窗口、绘制、打开、DPI、设备丢失）

**Files:**
- Create: `include/ofdview/ofdview.h`, `src/view/view_internal.hpp`, `src/view/view.cpp`, `src/api/ofdview_api.cpp`, `tests/test_view.cpp`
- Modify: `CMakeLists.txt:1`（`ofdview` 增加 `user32 gdi32 d3d11 dxgi shlwapi`）

**Interfaces:**
- Consumes: `Package`、`layout_page`、`D2dRenderer`、`FontProvider`、`ImageCache`。
- Produces: 公共 C API 中的 `ofd_view_create/destroy/hwnd/open/close/page_count/current_page/go_to_page/fit/set_zoom/zoom/last_error`（其余在 Task 14/15），以及内部：
  ```cpp
  namespace ofd::ui {
  struct ViewCore {                      // 非 COM 对象，由 HWND 的 GWLP_USERDATA 持有
    HWND hwnd{nullptr}; Package package; int current_page{0}; float zoom{1.0f};
    float scroll_y_dip{0.0f}; bool fit_width{true};
    std::unique_ptr<render::D2dDevice> device; std::unique_ptr<render::D2dRenderer> renderer;
    std::unique_ptr<render::FontProvider> fonts; std::unique_ptr<render::ImageCache> images;
    std::vector<DisplayList> page_cache;   // 最近 3 页
    std::string last_error;
    void on_paint(); void on_size(int w, int h); void relayout();
  };
  }
  ```

- [ ] **Step 1: 写失败测试（离屏，不显示窗口）**

```cpp
TEST(view_create_child_of_message_window)   // CreateWindowExW(WS_POPUP) 做 parent，ofd_view_create -> hwnd 非空且 IsWindow
TEST(view_open_minimal_package_reports_pages)
TEST(view_fit_width_uses_client_width)      // 控件宽 800 像素（96 DPI）-> zoom 使页宽 ≈ 800
TEST(view_zoom_clamped)                     // set_zoom(100) -> zoom() <= 8.0；set_zoom(0.001) -> >= 0.1
TEST(view_render_matches_offscreen_render)  // 控件 WM_PRINT/离屏位图与 render_display_list 结果一致（容差 ±2）
TEST(view_dpi_150_scales_correctly)         // 用 SetThreadDpiAwarenessContext + 伪造 dpi 的视图模型：页宽像素 = dip*1.5（Review Focus 5）
TEST(view_device_lost_recreates_target)     // 模拟 D2DERR_RECREATE_TARGET：销毁 target 后 on_paint 仍成功
TEST(view_open_missing_file_sets_last_error)
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter view_`
Expected: 链接失败（`ofd_view_create` 未定义）。

- [ ] **Step 3: 实现**

注册窗口类 `L"OfdViewControl"`（`CS_HREDRAW|CS_VREDRAW|CS_DBLCLKS`，`WndProc` 由 `GWLP_USERDATA` 取 `ViewCore`）。`ofd_view_options{uint32_t struct_size; uint32_t background_argb; uint32_t page_gap_dip;}`，`struct_size` 用于向后兼容（小于当前值则缺失字段用默认）。`on_paint`：`GetClientRect` → 若无 `ID2D1HwndRenderTarget` 则 `factory->CreateHwndRenderTarget(D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, ..., dpi, dpi), D2D1::HwndRenderTargetProperties(hwnd, size, D2D1_PRESENT_OPTIONS_NONE))`；`BeginDraw` → 背景 → 逐可见页 `SetTransform(Translate(0, page_top) * Scale(zoom))` → `D2dRenderer::draw` → `EndDraw`；`D2DERR_RECREATE_TARGET` 时释放 target 并 `InvalidateRect` 重试一次。`WM_SIZE` 时 `Resize` target 并按 `fit_width` 重算 zoom。DPI 用 `GetDpiForWindow`，`WM_DPICHANGED` 后重建 target 与布局。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `view_*` 通过。

- [ ] **Step 5: 提交**

```bash
git add include/ofdview/ofdview.h src/view src/api tests/test_view.cpp CMakeLists.txt
git commit -m "feat: win32 ofd view control shell with dpi and device-lost handling"
```

---

### Task 14: 交互（滚动、缩放、翻页、键盘、事件回调）

**Files:**
- Modify: `src/view/view.cpp`, `src/view/view_internal.hpp`, `include/ofdview/ofdview.h`
- Create: `tests/test_view_input.cpp`

**Interfaces:**
- Consumes: Task 13 的 `ViewCore`。
- Produces: 消息处理 + `ofd_view_set_event_callback`；事件类型：
  ```c
  typedef enum ofd_event_type { OFD_EVENT_DOC_OPENED, OFD_EVENT_PAGE_CHANGED,
                                OFD_EVENT_ZOOM_CHANGED, OFD_EVENT_ERROR } ofd_event_type;
  typedef struct ofd_event { ofd_event_type type; int page_index; float zoom; const char* message; } ofd_event;
  typedef void (*ofd_event_cb)(void* user, const ofd_event* ev);
  ```

- [ ] **Step 1: 写失败测试**

```cpp
TEST(view_wheel_scrolls_down)
TEST(view_wheel_at_bottom_does_not_overscroll)
TEST(view_ctrl_wheel_zooms_around_cursor)
TEST(view_keyboard_pagedown_advances_page)
TEST(view_keyboard_home_end_jump_first_last)
TEST(view_go_to_page_updates_current_and_scrolls)
TEST(view_fit_page_fits_entire_height)
TEST(view_zoom_clamps_to_range)          // 0.1 .. 8.0
TEST(view_events_fire_in_order)          // OPENED 后 PAGE_CHANGED(0)，再 go_to_page(1) -> PAGE_CHANGED(1)
TEST(view_event_callback_exception_is_contained) // 回调内抛异常不穿出 API（用 C++ 测试桩抛 std::runtime_error）
TEST(view_destroy_during_no_paint_is_safe)
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter view_`
Expected: 新用例失败（或编译失败）。

- [ ] **Step 3: 实现**

滚动：`scroll_y_dip` 上限 = 总内容高度 − 客户区高度；`WM_MOUSEWHEEL` 的 delta 取 `GET_WHEEL_DELTA_WPARAM/120 * 120dip`（`SystemParametersInfo(SPI_GETWHEELSCROLLLINES)` 存在时按行数）。`Ctrl+滚轮` 缩放：以鼠标位置为锚点，缩放后调整 `scroll_y_dip` 保持锚点下的文档坐标不动。`WM_KEYDOWN`：`VK_NEXT/VK_PRIOR/VK_HOME/VK_END/方向键`。`SetFocus` 时 `SetFocus` on click。回调：事件在状态变更**之后**同步派发，`message` 指向 `last_error` 的 UTF-8 缓冲；回调抛异常被 `try/catch` 吞掉并转 `OFD_EVENT_ERROR` 不计入状态。

- [ ] **Step 4: 跑测试确认通过**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部 `view_*` 通过。

- [ ] **Step 5: 提交**

```bash
git add src/view include/ofdview/ofdview.h tests/test_view_input.cpp
git commit -m "feat: scrolling, zooming, navigation and event callbacks"
```

---

### Task 15: 离屏导出、C++ 包装、demo 宿主与文档

**Files:**
- Modify: `src/api/ofdview_api.cpp`, `include/ofdview/ofdview.h`
- Create: `include/ofdview/ofdview.hpp`, `demo/main.cpp`, `demo/demo.rc`, `tests/test_export.cpp`, `tests/test_demo_smoke.cpp`
- Modify: `CMakeLists.txt:1`（新增 `ofdview_demo` 可执行目标，`WIN32`）

**Interfaces:**
- Consumes: 全部前序任务。
- Produces: `ofd_view_render_to_bitmap`、`ofd_view_free_bitmap`、`ofd::View`（RAII，`open/go_to_page/page_count/zoom/fit/render_to_png` 用 WIC PNG 编码器）、demo 可执行文件 `build/Debug/ofdview_demo.exe`。

- [ ] **Step 1: 写失败测试**

```cpp
TEST(export_bitmap_dimensions_match_zoom)  // 210x297mm @ zoom 1.0 -> 794x1123 像素（±1）
TEST(export_bitmap_is_pbgra_and_white_background)
TEST(export_bitmap_invalid_page_returns_invalid_arg)
TEST(export_free_bitmap_null_is_noop)
TEST(export_bitmap_of_text_page_has_dark_pixels)
TEST(cpp_wrapper_raii_opens_and_closes)
TEST(cpp_wrapper_exception_on_bad_path)     // 抛 std::system_error（或 ofd::Error），what() 非空
TEST(demo_binary_exists)                    // std::filesystem::exists(L"build/Debug/ofdview_demo.exe")
```

- [ ] **Step 2: 跑测试确认失败**

Run: `./build/Debug/ofdview_tests.exe --filter "export_|cpp_wrapper|demo_"`
Expected: 编译失败。

- [ ] **Step 3: 实现**

`render_to_bitmap`：WIC 位图 render target（`D2D1CreateFactory` + `IWICImagingFactory::CreateBitmap` + `factory->CreateWicBitmapRenderTarget`），白底 → `D2dRenderer::draw` → 复制 `Lock` 得到的 PBGRA 缓冲到 `CoTaskMemAlloc` 内存返回（`free_bitmap` 用 `CoTaskMemFree`）。`ofd::View` 只做句柄封装 + 错误码转 `ofd::Error`（`std::runtime_error` 派生，`what()` 为 `last_error`）。demo：`WinMain` + 工具栏（打开、上一页、下一页、缩放组合框、适合宽度）+ 状态栏页码，拖放文件（`WM_DROPFILES`）。

- [ ] **Step 4: 跑测试并手工验收 demo**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: 全部通过。
然后运行 `./build/Debug/ofdview_demo.exe`，用 `build/fixtures/sample.ofd`（由 `tests/ofd_fixture` 的生成器在构建后步骤写出）打开，确认：页面显示、滚轮滚动、ctrl+滚轮缩放、翻页、窗口缩放后仍清晰。

- [ ] **Step 5: 写 `README.md` 集成说明**

内容：5 行最小集成示例（`CMakeLists` 链接 + `ofd_view_create` + `ofd_view_open`）、API 一览表、构建命令、已知限制（对应 Spec 第 2 节非目标）。

- [ ] **Step 6: 提交**

```bash
git add include src demo tests CMakeLists.txt README.md
git commit -m "feat: offscreen export, c++ wrapper and demo host app"
```

---

## Self-Review

**1. Spec coverage**

| Spec 要求 | 任务 |
|---|---|
| ZIP/CRC/加固 | 3 |
| DEFLATE | 2 |
| XML（命名空间、实体、无 DTD） | 4 |
| 包/文档/页列表 | 5 |
| 资源（PublicRes/DocumentRes、字体、色彩空间、DrawParam、MultiMedia） | 6 |
| Content 模型（Text/Path/Image、PageBlock/Layer、CTM、Boundary） | 7 |
| 颜色（Gray/RGB/CMYK、Alpha）、毫米→DIP | 8 |
| 文字排版（DeltaX、字号、CTM） | 8 |
| 路径（Data 语法、填充/描边/虚线）、图像、裁剪、旋转变换 | 9 |
| D2D 渲染 + 像素测试 | 10 |
| 嵌入字体、回退链、降级计数 | 11 |
| WIC 图像 + LRU 缓存 | 12 |
| 控件窗口、DPI、设备丢失、适合宽度 | 13 |
| 滚动/缩放/翻页/键盘/事件 | 14 |
| `render_to_bitmap`、C++ 包装、demo、README | 15 |

**2. Step scan**：每个 Task 的 Step 3（实现）给出签名与检索到的常量；测试步骤给出用例名与断言值；没有 "handle edge cases" 之类空步骤。像素测试的容差（±2/通道）与几何容差（±2~3 px）已写死在用例里。

**3. Type consistency**：`DisplayList`/`GlyphRunItem`/`PathItem`/`ImageItem`/`ClipItem` 在 Task 8 定义、Task 9/10/11/12 使用，字段名一致（`advances_dip`、`origin_x`、`color_bgra`、`stroke_width_dip`、`transform`）。`ImageRequest` 在 Task 8 只有 `resource_id`，Task 12 扩展为携带 `bytes`——Task 12 的 Interfaces 块明确说明这是唯一的字段扩展点，其余代码不受影响。`ResourceSet` 的 `parse_resources` 在 Task 8/9 的排版入口通过 `LayoutInput::res` 传入，未重复定义。

**4. Review Focus**：5 条各有测试——RF1 → Task 8 `layout_text_short_deltax_padded`；RF2 → Task 8 `layout_color_clamped_in_item` + Task 9 `layout_path_object_uses_line_width_and_colors`；RF3 → Task 9 `layout_ctm_rotation_180_flips_origin` / `layout_ctm_negative_scale_recorded`；RF4 → Task 3 的 5 个 ZIP 拒绝用例；RF5 → Task 13 `view_dpi_150_scales_correctly`。字体降级（嵌入子集缺 cmap）虽不在五条之列，也由 Task 11 `font_provider_embedded_without_cmap_degrades` 钉住。

**5. Proportion**：Spec 约 200 行，计划 15 个任务；实现步骤只给签名、常量与算法名，未写函数体，避免成为代码抄本。

## Execution Handoff

计划已保存到 `docs/superpowers/plans/2026-12-03-ofdview-control.md`。
