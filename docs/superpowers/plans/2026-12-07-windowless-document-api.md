# Windowless document API Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A pdfium-shaped, windowless C API over this project's own page path: init, open a document, page count and size in points, open a page, render it into a caller-owned BGRA surface at any multiple-of-90 rotation, close.

**Architecture:** The window-free half of the control's page path (`SealSet`, seal loading and placement, `ViewCore::lay_out_page`'s body) moves into `src/ofd/page_layout.*`, and both faces call it. `src/doc/doc_core.*` adds one open document (package, resources, seals, one backend, a small page cache) and the surface compose: render the page through `render::Backend::render_page`, then rotate and blit it into the caller's buffer. `src/api/ofd_doc_api.cpp` is the exception-free C surface with a thread-local last error.

**Tech Stack:** C++20, MSVC (Visual Studio 18 2026), CMake preset `vs2026-x64`, the hand-rolled test framework in `tests/` run through CTest. No new dependency, no new target.

**Spec:** `docs/superpowers/specs/2026-12-07-windowless-document-api-design.md`

## Global Constraints

- Build: `cmake --build build --config Debug --parallel`. Test: `ctest --test-dir build -C Debug --output-on-failure`. One case: `./build/Debug/ofdview_tests.exe --filter <substring>`; a case needing one backend names it with `TEST_REQUIRES_BACKEND` and runs under `OFDVIEW_BACKEND=direct2d|gdiplus`.
- The suite reports 584 tests, 0 failures before this plan; both CTest entries must be green at every commit.
- Files are committed CRLF (`git config core.autocrlf` is `true`): a tool-written file arrives LF, so normalise each touched file before `git add` (`python -c "p='<file>';d=open(p,'rb').read().replace(b'\r\n',b'\n').replace(b'\n',b'\r\n');open(p,'wb').write(d)"`) and check with `git ls-files --eol <file>`.
- `/W4 /WX /permissive- /utf-8` on every target. `src/ofd` may not include anything from `src/render`; `include/ofdview/ofd_doc.h` may not include `<windows.h>`, `src/render/**` or `src/view/**`.
- No existing public name changes. `ofd_status` and `ofd_backend` move into `include/ofdview/ofd_status.h` with their spellings and values untouched; `ofdview.h` includes that header.
- Nothing throws across the C boundary: every new entry point answers a status (or null/0/""), and the reason is the thread-local last error.
- Untouched: `src/render/**`, `src/ofd/schema/**`, `src/ofd/layout*.{cpp,hpp}`, `src/ofd/display_list.hpp`.

## Review Focus

Each line is pinned by a test in the task that owns the code.

1. A page whose own `PhysicalBox` differs from `Document.xml`'s `PageArea`: both `ofd_doc_page_size` and `ofd_page_size` must answer the page's own box, in points. Task 3.
2. `ofd_page_render` into a box that runs off the surface's edge, and into a surface with a padded stride: nothing outside the box may be written, no row may be skipped. Task 4.
3. `ofd_page_render` with `rotate` 90 on a page wider than tall: the drawn box must be the rotated size (90 swaps the fit), and `rotate` 45 must be refused. Task 5.
4. Closing a document while a page handle from it is open: the handle must not read freed memory; the API's rule is that pages are closed first, and the test pins that a page handle after `ofd_doc_close` is refused rather than followed. Task 6.
5. Any document entry point called on a thread that never called `ofd_init`: a status, never a crash or a silent render. Task 6.

## File Structure (end state)

| File | Responsibility |
|---|---|
| `include/ofdview/ofd_status.h` | `ofd_status`, `ofd_backend` - the enums both public headers need |
| `include/ofdview/ofd_doc.h` | the document API; full contracts in comments, no Windows types |
| `src/ofd/page_layout.hpp/.cpp` | `SealSet`, `load_seals`, `append_seals`, `lay_out_page` - the shared page path |
| `src/doc/doc_core.hpp/.cpp` | `DocCore`, `PageCore`, `Surface`, `render_surface()` |
| `src/api/ofd_doc_api.cpp` | the C surface, the per-thread init refcount and last error |
| `tests/test_doc_api.cpp` | the new cases |
| `src/view/view.cpp`, `src/view/view_internal.hpp` | lose the moved code; behaviour unchanged |
| `include/ofdview/ofdview.h` | includes `ofd_status.h`; the two enums leave it |

---

### Task 1: the shared enum header

**Files:**
- Create: `include/ofdview/ofd_status.h`
- Modify: `include/ofdview/ofdview.h` (the `ofd_status` and `ofd_backend` enum blocks, the `#include <windows.h>` line above them)
- Test: existing suite (this task adds no new case)

**Interfaces:**
- Produces: `ofd_status` (OFD_OK, OFD_E_INVALID_ARG, OFD_E_OPEN_FAILED, OFD_E_PARSE_FAILED, OFD_E_UNSUPPORTED, OFD_E_NO_MEMORY, OFD_E_RENDER_FAILED, OFD_E_BACKEND_UNAVAILABLE) and `ofd_backend` (OFD_BACKEND_AUTO, OFD_BACKEND_DIRECT2D, OFD_BACKEND_GDIPLUS), unchanged in spelling and value, now declared once in `ofdview/ofd_status.h` behind `OFDVIEW_OFD_STATUS_H`.

- [ ] **Step 1: Move the two enums, with their comments, into `include/ofdview/ofd_status.h`**

The file includes only `<stdint.h>`, opens `extern "C"` under `__cplusplus`, and carries the comments the enums already have in `ofdview.h` verbatim. `ofdview.h` includes it instead of declaring them, and keeps its own `#include <windows.h>` (it still needs `HWND`).

- [ ] **Step 2: Build and run the suite**

Run: `cmake --build build --config Debug --parallel && ctest --test-dir build -C Debug --output-on-failure`
Expected: both entries pass, `584 tests, 0 failures`.

- [ ] **Step 3: Commit**

```bash
git add include/ofdview/ofd_status.h include/ofdview/ofdview.h
git commit -m "refactor: share the status and backend enums between both public headers"
```

---

### Task 2: the shared page path

**Files:**
- Create: `src/ofd/page_layout.hpp`, `src/ofd/page_layout.cpp`
- Modify: `src/view/view_internal.hpp` (members `seals`, `seal_packages`, `seal_lists`; methods `load_seals`, `append_seals`), `src/view/view.cpp` (bodies at `load_seals`, `append_seals`, `lay_out_page`)
- Modify: `CMakeLists.txt` (the `ofdview` source list)
- Test: `tests/test_doc_api.cpp` (new file: one case only, which Task 3 grows)

**Interfaces:**
- Produces, in `namespace ofd`:

```cpp
struct SealSet {
  std::vector<SealStamp> stamps;
  std::vector<std::optional<Package>> packages;  // one per stamp, kept alive for the layout
  std::vector<DisplayList> lists;                // one per stamp, empty when it cannot be read
};

SealSet load_seals(const Package& package);                      // never throws
void append_seals(DisplayList& list, const Package& package, const SealSet& seals, int index0);
DisplayList lay_out_page(const Package& package, const ResourceSet& resources,
                         const SealSet& seals, int index0, std::string* report);
```

`lay_out_page` throws `PackageError` when the page cannot be read, exactly as the moved code did, and writes the one diagnostic message into `*report` when it is not null.

- Consumes: `ofd::read_seals`, `ofd::Package`, `ofd::ResourceSet`, `ofd::layout_page`, and the schema diagnostics - all already in `src/ofd`.

- [ ] **Step 1: Write the failing test**

`tests/test_doc_api.cpp`, first case: the shared path lays a fixture page out and puts a seal on it.

```cpp
TEST(shared_path_lays_out_a_page_and_its_seal) {
  const std::vector<std::byte> bytes = make_sealed_ofd(/*seal_children=*/"", "1");
  const ofd::Package package = ofd::Package::open_bytes(copy_bytes(bytes));
  const ofd::ResourceSet resources = ofd::load_resources(package);
  const ofd::SealSet seals = ofd::load_seals(package);
  CHECK_EQ(seals.stamps.size(), static_cast<std::size_t>(1));
  std::string report;
  const ofd::DisplayList list = ofd::lay_out_page(package, resources, seals, 0, &report);
  CHECK(list.width_dip > 0.0f);
  CHECK(list.height_dip > 0.0f);
  CHECK_EQ(report, std::string());
  CHECK(!list.items.empty());
}
```

(Read `make_sealed_ofd`'s signature in `tests/ofd_fixture.hpp` and pass what it takes for one stamp on page "1"; the case passes whatever the fixture needs, the assertions above stay.)

- [ ] **Step 2: Run it and watch it fail to compile**

Run: `./build/Debug/ofdview_tests.exe --filter shared_path`
Expected: build failure, `ofd::SealSet` undeclared.

- [ ] **Step 3: Move the code**

`src/ofd/page_layout.hpp` declares the four names above with the comments `view_internal.hpp` has for `load_seals`/`append_seals` and `lay_out_page`'s body has for its two rules (the page's own box, the report). `src/ofd/page_layout.cpp` holds the bodies moved verbatim from `view.cpp` (the seal loop including the picture-only branch, `box_clip`, `append_seals`, and `ViewCore::lay_out_page` with `package`/`resources`/`seals` now parameters and `report_error(...)` replaced by writing to `*report`).

`ViewCore` then keeps: `std::optional<ofd::Package> package`, `ofd::ResourceSet resources`, `ofd::SealSet seals`, the page cache, and its two reporting paths unchanged. `load_seals()` and `append_seals()` members are deleted; `open()` calls `seals = ofd::load_seals(*package)`; `lay_out_page(index)` calls `ofd::lay_out_page(*package, resources, seals, index, &report)` and keeps the `report_error(std::move(report))` it already does before pushing into the cache.

- [ ] **Step 4: Run the suite**

Run: `cmake --build build --config Debug --parallel && ctest --test-dir build -C Debug --output-on-failure`
Expected: both entries green; `585 tests, 0 failures` (the new case).

- [ ] **Step 5: Commit**

```bash
git add src/ofd/page_layout.hpp src/ofd/page_layout.cpp src/view/view.cpp src/view/view_internal.hpp CMakeLists.txt tests/test_doc_api.cpp
git commit -m "refactor: move the page path a windowless caller shares out of the control"
```

---

### Task 3: an open document and its pages

**Files:**
- Create: `src/doc/doc_core.hpp`, `src/doc/doc_core.cpp`
- Modify: `src/ofd/units.hpp` (one constant), `CMakeLists.txt`
- Test: `tests/test_doc_api.cpp`

**Interfaces:**
- Produces, in `namespace ofd::doc`:

```cpp
// One page drawn into: the caller's pixels, rows `stride` bytes apart.
struct Surface { std::uint8_t* pixels; int width; int height; int stride; };

class DocCore {
 public:
  // Throws DocOpenError when the file cannot be read, PackageError when it is not a package,
  // BackendUnavailable when no rasteriser can be made.
  static std::unique_ptr<DocCore> open_path(const std::wstring& path);
  static std::unique_ptr<DocCore> open_memory(std::vector<std::byte> bytes);
  int page_count() const noexcept;
  render::BackendKind backend_kind() const noexcept;
  // The page's laid-out size in points (1/72 in). Throws PackageError when the page is unreadable.
  void page_size_pt(int index0, double* width_pt, double* height_pt);
  // The laid-out page, cached; `*report` is the message the control would raise, "" when none.
  const DisplayList& page_list(int index0, std::string* report);
  render::Backend& backend() noexcept;
};

// One open page: which page of which document. Holds no list of its own.
struct PageCore { DocCore* document; int index0; };
```

`ofd/units.hpp` gains `inline constexpr float kPtPerDip = 72.0f / 96.0f;` and `dip_to_pt()`.
`DocCore` keeps at most `kPageCacheLimit = 3` laid-out pages, newest last, like the control.

- Consumes: `ofd::Package`, `ofd::ResourceSet`, `ofd::SealSet`, `ofd::lay_out_page`, `render::create`, `render::Backend::reset_document`.
- Throws: `ofd::doc::DocOpenError` (unreadable file), `ofd::PackageError`, `ofd::ui::BackendUnavailable` is in `src/view` - so `DocCore` throws its own `BackendUnavailable` declared in `doc_core.hpp` instead, with the same meaning.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(doc_page_size_is_points_and_prefers_the_page_box) {
  const std::vector<std::byte> bytes = make_page_ofd(content_children, 210.0f, 297.0f);
  std::unique_ptr<ofd::doc::DocCore> doc = ofd::doc::DocCore::open_memory(copy_bytes(bytes));
  REQUIRE(doc != nullptr);
  CHECK_EQ(doc->page_count(), 1);
  double width_pt = 0.0, height_pt = 0.0;
  doc->page_size_pt(0, &width_pt, &height_pt);
  CHECK_NEAR(width_pt, 210.0 * 72.0 / 25.4, 0.01);
  CHECK_NEAR(height_pt, 297.0 * 72.0 / 25.4, 0.01);
}

TEST(doc_page_size_reads_the_page_box_not_the_document_page_area) {
  // Document.xml says 210 x 297 mm; the page's own PhysicalBox says 100 x 50 mm.
  ...
  CHECK_NEAR(width_pt, 100.0 * 72.0 / 25.4, 0.01);
  CHECK_NEAR(height_pt, 50.0 * 72.0 / 25.4, 0.01);
}

TEST(doc_open_distinguishes_an_unreadable_file_from_a_bad_package) {
  CHECK_THROWS(ofd::doc::DocOpenError, ofd::doc::DocCore::open_path(L"no such file.ofd"));
  CHECK_THROWS(ofd::PackageError, ofd::doc::DocCore::open_memory(copy_bytes(as_bytes("nope"))));
}

TEST(doc_reports_its_backend) {
  ...  CHECK(doc->backend_kind() == ofd::render::Backend::Direct2D || ...GdiPlus);
}
```

The second case needs a page with its own `PhysicalBox`: build it with `make_page_ofd` and a `Content` root whose `Area` carries `PhysicalBox="0 0 100 50"` - read `make_page_ofd`'s parameters and the page fixture's `Area` handling to place it; if the fixture writes no `Area`, write the page XML through `ZipWriter` the way `tests/test_layout_resolution.cpp` does. Pin the mm-to-point values above.

- [ ] **Step 2: Run and watch them fail**

Run: `./build/Debug/ofdview_tests.exe --filter doc_`
Expected: build failure, `ofd::doc` undeclared.

- [ ] **Step 3: Implement**

`doc_core.cpp`: read the file the way `read_document` does in `view.cpp` (bytes, `DocOpenError` with the UTF-8 path from `ofd::detail::utf8_path`), then `Package::open_bytes`, `load_resources`, `load_seals`, and a backend from `render::create(kind, allow_fallback, &error)`. `page_list` returns from the cache or lays out and pushes; `page_size_pt` reads the cached-or-laid-out list's `width_dip`/`height_dip` through `dip_to_pt`.

- [ ] **Step 4: Run**

Run: `cmake --build build --config Debug --parallel && ./build/Debug/ofdview_tests.exe --filter doc_`
Expected: the four cases pass.

- [ ] **Step 5: Full suite, then commit**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: both green, `589 tests, 0 failures`.

```bash
git add src/doc/doc_core.hpp src/doc/doc_core.cpp src/ofd/units.hpp CMakeLists.txt tests/test_doc_api.cpp
git commit -m "feat: open a document and ask its pages' sizes without a window"
```

---

### Task 4: render a page into the caller's surface

**Files:**
- Modify: `src/doc/doc_core.hpp`, `src/doc/doc_core.cpp`
- Test: `tests/test_doc_api.cpp`

**Interfaces:**
- Produces:

```cpp
// Draws page `page.index0` into `surface`: the page's paper and content, scaled uniformly to fit
// the `width` x `height` box whose top-left pixel is (`left`, `top`), rotated clockwise by
// `rotate` degrees (0, 90, 180 or 270), clipped to the surface. Pixels the page covers are
// opaque white paper first. Returns false with `*error` set on failure.
bool render_surface(DocCore& document, const PageCore& page, const Surface& surface, int left,
                    int top, int width, int height, int rotate, std::string* error);
```

- Consumes: `DocCore::page_list`, `DocCore::page_size_pt`, `render::Backend::render_page`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(doc_render_fills_the_box_with_paper_and_ink) {
  // A page 100 x 50 pt with one black rectangle over the whole page.
  ofd::doc::Surface surface = surface_of(64, 64);            // caller's buffer, white sentinel
  ... render at left 0, top 0, width 100, height 50, rotate 0 ...
  CHECK(pixel_at(surface, 49, 24) == black);
  // outside the box is untouched: the sentinel survived
  CHECK(pixel_at(surface, 60, 60) == sentinel);
}

TEST(doc_render_respects_a_padded_stride_and_the_box_origin) {
  // stride = width*4 + 16, box at (10, 7)
  ... CHECK(no pixel changed outside the box, no row written across a row's padding) ...
}

TEST(doc_render_clips_a_box_that_runs_off_the_surface) {
  // left = -20, top = -10: the case must return true and draw the part that is inside
}

TEST(doc_render_refuses_a_box_with_no_size) { CHECK(!render_surface(..., 0, 0, 0, 10, 0, 0, &err)); }
```

The pixel helpers: reuse `tests/pixel.hpp` where it fits; a `ofd::doc::Surface` over a `std::vector<uint8_t>` with a sentinel fill is all the other cases need.

- [ ] **Step 2: Run and watch them fail**

Run: `./build/Debug/ofdview_tests.exe --filter doc_render`
Expected: build failure, `render_surface` undeclared.

- [ ] **Step 3: Implement `render_surface`**

Order of work inside: validate, compute the page's size in points, `scale = min(width / page_w_pt, height / page_h_pt)` (rotation-independent for 0/180; see Task 5 for 90/270), call `backend().render_page(list, scale * (96.0 / 72.0), dpi, &bitmap, &reason)`, then blit `bitmap` rows into `surface` at (`left`, `top`) with the intersection clip. The blit is the only loop: per row, `memcpy` the overlapping run. The page is already cleared to opaque white by the backend, so no separate paper pass.

- [ ] **Step 4: Run, full suite, commit**

Run: `cmake --build build --config Debug --parallel && ctest --test-dir build -C Debug --output-on-failure`
Expected: both green, `593 tests, 0 failures`.

```bash
git add src/doc/doc_core.hpp src/doc/doc_core.cpp tests/test_doc_api.cpp
git commit -m "feat: compose a page into a caller's surface at an offset and inside a box"
```

---

### Task 5: rotation

**Files:**
- Modify: `src/doc/doc_core.cpp`
- Test: `tests/test_doc_api.cpp`

**Interfaces:**
- Produces: the `rotate` branch of `render_surface`, `0|90|180|270` only, anything else false.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(doc_render_rotates_clockwise_by_quarters) {
  // page 100 x 50 pt, black top-left quadrant, white elsewhere; box 50 x 100 at rotate 90
  // the black quadrant must land top-right of the box
}

TEST(doc_render_refuses_a_rotation_that_is_not_a_quarter) {
  CHECK(!render_surface(..., 45, &err));
  CHECK(*err == "rotate must be 0, 90, 180 or 270");
}
```

- [ ] **Step 2: Run and watch them fail**

Run: `./build/Debug/ofdview_tests.exe --filter doc_render_rotates`
Expected: the first case fails its pixel assertion; the second fails on the message.

- [ ] **Step 3: Implement**

The fit uses the rotated page size (90 and 270 swap width and height). After `render_page`, rotate the bitmap into a second buffer (clockwise: 90 maps `src(x, y)` to `dst(h - 1 - y, x)`), then blit that. Keep the quarter as a 0..3 count.

- [ ] **Step 4: Run, full suite, commit**

Run: `cmake --build build --config Debug --parallel && ctest --test-dir build -C Debug --output-on-failure`
Expected: `595 tests, 0 failures`.

```bash
git add src/doc/doc_core.cpp tests/test_doc_api.cpp
git commit -m "feat: render a page rotated by a quarter turn"
```

---

### Task 6: the C API

**Files:**
- Create: `include/ofdview/ofd_doc.h`, `src/api/ofd_doc_api.cpp`
- Modify: `CMakeLists.txt`
- Test: `tests/test_doc_api.cpp`

**Interfaces:**
- Produces: every declaration of the spec's "The API (decided)" section, spelled exactly as written there, plus the `ofd_init_options` and `ofd_surface` structures the spec names.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(doc_api_init_is_per_thread_and_refcounted) {
  CHECK_EQ(ofd_doc_page_count(nullptr), 0);
  CHECK_EQ(ofd_init(nullptr), OFD_OK);
  CHECK_EQ(ofd_init(nullptr), OFD_OK);
  CHECK_EQ(ofd_init(nullptr), OFD_OK);
  ofd_shutdown(); ofd_shutdown();
  // still initialised, so an open still works
  ... open a fixture file written to a temp dir, page count 1 ...
  ofd_shutdown();
}
```

plus, on a thread that never initialised:

```cpp
TEST(doc_api_refuses_a_thread_that_never_initialised) {
  std::thread worker([] {
    ofd_doc* doc = nullptr;
    CHECK_EQ(ofd_doc_open(L"whatever.ofd", &doc), OFD_E_INVALID_ARG);
    CHECK(doc == nullptr);
    CHECK(ofd_last_error() == OFD_E_INVALID_ARG);
  });
  worker.join();
}
```

and the surface path with the public header only: init, open from memory, page open, `ofd_surface_init` over a `std::vector`, render, `ofd_surface_free`, sizes in points, rotations, `ofd_page_report`, error statuses and messages, an out-of-range page, a page handle used after its document closed (refused with `OFD_E_INVALID_ARG`), `ofd_surface_alloc`.

- [ ] **Step 2: Run and watch them fail**

Run: `./build/Debug/ofdview_tests.exe --filter doc_api`
Expected: build failure, `ofd_doc.h` not found.

- [ ] **Step 3: Implement the header, then the surface**

The header: every function documented with the contract the spec pins (init per thread and refcounted; the settled backend per thread; points; the fit/rotate/paper/clip rules; surface formats and stride; the last-error pair; lifetime rules: pages before documents, documents belong to their thread). No `<windows.h>`: paths are `const wchar_t*`, which needs no Windows header.

The `.cpp`: `thread_local` init refcount, backend request and last-error pair; `resolve_options` honouring `struct_size`; each entry point wrapped by one `guard()` that catches `std::bad_alloc` → `OFD_E_NO_MEMORY`, `DocOpenError` → `OFD_E_OPEN_FAILED`, `PackageError`/`SchemaError` → `OFD_E_PARSE_FAILED`, `BackendUnavailable` → `OFD_E_BACKEND_UNAVAILABLE`, anything else → `OFD_E_RENDER_FAILED` for render / `OFD_E_UNSUPPORTED` for layout, and records the message. `ofd_doc` is `DocCore`, `ofd_page` is `PageCore`, both by pointer cast.

- [ ] **Step 4: Run, full suite both backends, commit**

Run: `ctest --test-dir build -C Debug --output-on-failure` and `./build/Debug/ofdview_tests.exe` (both backends: the default run plus `--skip-backend direct2d`).
Expected: both entries green, and the final count is `601 tests, 0 failures` on the first run.

```bash
git add include/ofdview/ofd_doc.h src/api/ofd_doc_api.cpp CMakeLists.txt tests/test_doc_api.cpp
git commit -m "feat: the windowless document API, shaped like pdfium's"
```

---

### Task 7: document it

**Files:**
- Modify: `README.md`

- [ ] **Step 1: Add a section after "Integrating the control"**

"The document API (headless)": the header, the six-call sequence with a working snippet (init, open, page count, page size in points, surface init/alloc, render, close, shutdown), what the pixels are (premultiplied BGRA, opaque white paper, the caller's stride), the fit/rotate/box rules, per-thread init and per-thread documents, that the pages are the control's pages and the backends still differ pixel-for-pixel, and the last-error pair. Add one row per function group to "The API at a glance", and note in "Known limitations" that this API has no text extraction, no PDF/PNG output and no signature verification, since the control's list applies to it too.

- [ ] **Step 2: Prove the README's snippet compiles and draws**

Add `tests/test_doc_api.cpp`'s last case: the snippet's exact sequence, on a fixture package written to a temp file, asserting `OFD_OK` at every step and that the last bitmap has ink.

- [ ] **Step 3: Full suite, commit**

Run: `ctest --test-dir build -C Debug --output-on-failure`
Expected: both green, `602 tests, 0 failures`.

```bash
git add README.md tests/test_doc_api.cpp
git commit -m "docs: the windowless document API"
```

---

## Self-review

- Spec coverage: goals map to Tasks 3-6; the "pixel equality" promise is Task 4's comparison against the control's own export (the test renders the same page through `ofd_view_render_to_bitmap` at the same scale and compares bytes per backend - add that assertion to Task 4's first case); the anti-goal is the Task 2 extraction; constraints are the Global Constraints.
- Type consistency: `Surface`, `DocCore`, `PageCore`, `render_surface`, `SealSet`, `load_seals`, `append_seals`, `lay_out_page` are spelled the same way wherever they appear above.
- Review Focus: five lines, each pinned by the task named beside it.
