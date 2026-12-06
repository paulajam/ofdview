# Collapsing the content layer into layout — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `layout.cpp` reads `schema::Page` directly, with one painting method per object type in its own file; `src/ofd/content.{hpp,cpp}` and its duplicate object model are deleted.

**Architecture:** Two phases. Phase 1 gives the layout pass a `PagePainter` class and splits it into one file per object, still reading `PageContent` — pure structure, no behaviour change. Phase 2 swaps `LayoutInput` to `schema::Page`, moves the resolution rules `content.cpp` held into the painter, deletes `content.*`, and ports its 61 tests back as display-list assertions.

**Tech Stack:** C++20, MSVC (Visual Studio 18 2026), CMake preset `vs2026-x64`, hand-rolled test framework in `tests/` run through CTest.

**Spec:** `docs/superpowers/specs/2026-12-06-collapsing-the-content-layer-design.md`

## Global Constraints

- Build: `cmake --build build --config Debug --parallel`. Test: `ctest --test-dir build -C Debug --output-on-failure`. One test: `./build/Debug/ofdview_tests.exe --filter <substring>`; a backend-specific test needs `OFDVIEW_BACKEND=direct2d` (or `gdiplus`) in the environment.
- Two CTest suites: `ofdview_tests_direct2d`, `ofdview_tests_gdiplus`. Both must be green at every commit.
- The suite currently reports 548 tests. Do not target that number: 61 content tests are removed in Task 5 and re-added by Tasks 6–9. Every task states what it expects to see; the last task reports the final count.
- Files must be committed as CRLF (`git config core.autocrlf` is `true`). Anything written by a tool arrives as LF: before `git add`, normalise each touched file (`python -c "p='<file>';d=open(p,'rb').read().replace(b'\r\n',b'\n').replace(b'\n',b'\r\n');open(p,'wb').write(d)"`). Check with `git ls-files --eol <file>` (`w/crlf`).
- Untouched: `src/render/**` (both backends and everything under `src/render/gdiplus/`), `src/ofd/schema/**`, `src/ofd/display_list.hpp`, everything under `include/ofdview/`.
- New `.cpp` files go into the `ofdview` source list (`CMakeLists.txt:33-51`); new test sources into the test list (`CMakeLists.txt:86-90`).
- No test expectation may change, except the deliberate differences in the spec: `ContentError` → `SchemaError` (same API status), the two dead template-size lines in `view.cpp`, and the depth bound 32 → 64 for inline composites.
- `layout_page()` keeps its contract: it never throws; an unresolvable font, image or package entry degrades that item only.

## Review Focus

Each line is pinned by a test in the task that owns the code.

1. A page declaring a **Body** `Template` before a **Background** one whose `Area` differs: the page size must come from the first template in *document* order, not slot order. Task 9.
2. A text `Clip` area with no `Size`: it must stay a zero-size region, not become 3.5 mm. Task 8.
3. A composite whose `ResourceID` names a `CompositeGraphicUnit` that holds it again: the paint recursion must stop, not overflow. Task 9.
4. `CT_Text` with `HScale="0"` or `HScale="9"`: the run must clamp to 1, not produce a degenerate or absurdly wide run. Task 6.
5. A `Content.xml` root that is not `ofd:Page`: `ofd_view_open` must still return `OFD_E_PARSE_FAILED`. Task 9.

## File Structure (end state)

| File | Responsibility |
|---|---|
| `src/ofd/layout.hpp` | `LayoutInput` (`schema::Page`, ordered template list, `PageInfo`, `ResourceSet`, `fetch_entry`), `layout_page` |
| `src/ofd/layout_internal.hpp` | `PagePainter` (one method per object), `FontStore`, `ImageStore`, `DecodedCode`, `ResolvedPen`, `ResolvedClip` |
| `src/ofd/layout.cpp` | `layout_page`: page size and area precedence, slot order, depth constant |
| `src/ofd/layout_paint.cpp` | pen resolution along the draw-parameter chain, paints and gradients, clips |
| `src/ofd/layout_text.cpp` | escapes, code decoding, advances, directions, glyph runs |
| `src/ofd/layout_path.cpp` | path data to segments, stroke styling |
| `src/ofd/layout_image.cpp` | image placement, mask, opacity |
| `src/ofd/layout_composite.cpp` | the container walk, composite content (inline and by resource) |
| `src/ofd/content.hpp`, `src/ofd/content.cpp` | **deleted** |

## Deviation from the spec's commit count

The spec says "two green commits". This plan commits per task (ten), because a phase that spans four files is reviewed better in four pieces, and the phase boundary is where the big commit sits (Task 5). The two *phases* are unchanged.

---

### Task 1: `PagePainter` carries the layout state

**Files:**
- Create: `src/ofd/layout_internal.hpp`
- Modify: `src/ofd/layout.cpp` (its anonymous-namespace functions become members)
- Modify: `CMakeLists.txt` (no new source yet — header only)

**Interfaces:**
- Consumes: today's `layout.cpp` free functions (`frame` helpers, `add_text`, `add_path`, `add_image`, `paint_object`, `paint_layers`, `clip_item`, `clip_area_item`, the `object_*` accessors).
- Produces:

```cpp
namespace ofd {

class PagePainter {
 public:
  PagePainter(const LayoutInput& in, DisplayList& list);
  // Paints every layer of one slot. `slot` unset paints all layers in document order:
  // what a template page's own content asks for.
  void paint_layers(const PageContent& content, std::optional<PaintOrder> slot);

 private:
  void paint_objects(const std::vector<ContentObject>& objects, const Frame& frame, int depth);
  void paint_object(const ContentObject& object, const Frame& frame, int depth);
  void paint_text(const TextObject& text, const Frame& frame);
  void paint_path(const PathObject& path, const Frame& frame);
  void paint_image(const ImageObject& image, const Frame& frame);
  void paint_composite(const CompositeObject& composite, const Frame& frame, int depth);

  std::optional<ClipItem> clip_area_item(const ClipArea& area, const Frame& frame);
  void append_paint(/* today's parameters */);

  FontStore fonts_;
  ImageStore images_;
  DisplayList& list_;
  const LayoutInput& in_;
};

}  // namespace ofd
```

`using Frame = Matrix;` moves into `layout_internal.hpp` with the comment it has today.

- [ ] **Step 1: Write the header** with the class declaration above, `#include "ofd/content.hpp"`, `"ofd/layout.hpp"`, `"ofd/display_list.hpp"`. Add the include-guard style of the other headers (`#pragma once` plus the explanatory comment at the top, in the voice of `layout.hpp`).
- [ ] **Step 2: Move the bodies** from `layout.cpp`'s anonymous namespace into the class. Keep every body exactly as it is; change only the signature and the references to `list`, `fonts`, `images`, `in` (they become members). `object_clips` / `object_boundary` / `object_ctm` / `object_has_boundary` stay free functions in `layout.cpp` for now and are declared in the header.
- [ ] **Step 3: Rewrite `layout_page`** to build `PagePainter painter(in, list);` and call `painter.paint_layers(...)` in the same slot order it uses today.
- [ ] **Step 4: Build and test**

Run: `cmake --build build --config Debug --parallel && ctest --test-dir build -C Debug --output-on-failure`
Expected: build clean, both suites green, **548 tests**.

- [ ] **Step 5: CRLF and commit**

```bash
git add src/ofd/layout_internal.hpp src/ofd/layout.cpp
git commit -m "refactor: give the layout pass an object to carry its state"
```

---

### Task 2: text painting in its own file

**Files:**
- Create: `src/ofd/layout_text.cpp`
- Modify: `src/ofd/layout_internal.hpp` (`FontStore`, `paint_text` declaration), `src/ofd/layout.cpp` (bodies removed), `CMakeLists.txt:33-51` (`src/ofd/layout_text.cpp`)

**Interfaces:**
- Consumes: Task 1's `PagePainter`.
- Produces: `PagePainter::paint_text(const TextObject&, const Frame&)` and, private to `layout_text.cpp`:

```cpp
// One TextCode with the escapes decoded and the advances expanded: the layout's own
// view of it, not a model of the document.
struct DecodedCode {
  std::string text;
  float x{0};
  float y{0};
  std::vector<float> delta_x_mm;
  std::vector<float> delta_y_mm;
};
```

- [ ] **Step 1: Create `layout_text.cpp`** and move, unchanged: `utf8_spans`, `utf8_length`, `write_residual_transform`, `text_color`, `paint_word`, `object_opacity`, `append_paint`, `advances`, `rises`, `ResolvedFont`, `class FontStore`, `GlyphRunMap`, `glyph_ids_for`, `turn_residual`, `append_turned_runs`, and `add_text` (as `PagePainter::paint_text`).
- [ ] **Step 2: Split `paint_text`.** It is 129 lines and does six things. Extract the per-code body into

```cpp
// One TextCode as the run(s) it paints. `shared` carries what every code of the object
// shares: font, paints, size, pen, the residual transform and the direction.
void PagePainter::paint_code(const TextCode& code, const TextShared& shared, int code_index);
```

with

```cpp
struct TextShared {
  ResolvedFont font;
  std::uint32_t color;
  int gradient{-1};
  std::uint32_t stroke_color;
  int stroke_gradient{-1};
  float size_dip{0};
  float row_step{0};
  float scale{1};
  int turn{0};
  bool vertical{false};
  bool fill{true};
  bool stroke{false};
  float stroke_width_dip{0};
  std::vector<float> dash;
  float dash_offset_dip{0};
  CapStyle cap{CapStyle::Butt};
  JoinStyle join{JoinStyle::Miter};
  float miter_limit{4.234f};
  float transform[6]{1, 0, 0, 1, 0, 0};
};
```

The `TextShared` fields are exactly the values today's `add_text` computes before its `for` loop, so the move is mechanical. `paint_text` becomes: compute `TextShared`, then `for` over `codes` calling `paint_code`.

- [ ] **Step 3: Build and test**

Run: `cmake --build build --config Debug --parallel && ctest --test-dir build -C Debug --output-on-failure`
Expected: **548 tests** green. The layout text tests (`test_layout_text.cpp`, 26 tests) are the ones that would catch a mis-moved field.

- [ ] **Step 4: CRLF and commit**

```bash
git add src/ofd/layout_text.cpp src/ofd/layout_internal.hpp src/ofd/layout.cpp CMakeLists.txt
git commit -m "refactor: move text painting into its own file"
```

---

### Task 3: paths, and the shared paint/clip helpers

**Files:**
- Create: `src/ofd/layout_path.cpp`, `src/ofd/layout_paint.cpp`
- Modify: `src/ofd/layout_internal.hpp`, `src/ofd/layout.cpp`, `CMakeLists.txt:33-51`

**Interfaces:**
- Consumes: Task 1/2.
- Produces: `PagePainter::paint_path(const PathObject&, const Frame&)`; in `layout_paint.cpp` `PagePainter::append_paint`, `PagePainter::clip_item`, `PagePainter::clip_area_item`, plus `dash_lengths(std::string_view)` declared in the header (it is used by both text and path).

- [ ] **Step 1: Create `layout_path.cpp`** with `is_space`, `dash_lengths`, and `add_path` as `PagePainter::paint_path`. Move `compose` / `object_frame` there too (they are frame arithmetic, used by every painter — if two files need them, they go in the header as `inline`).
- [ ] **Step 2: Create `layout_paint.cpp`** with `paint_word`, `object_opacity`, `append_paint`, `clip_item`, `clip_area_item`. `paint_word`/`object_opacity` leave `layout_text.cpp`.
- [ ] **Step 3: Build and test**

Run: `cmake --build build --config Debug --parallel && ctest --test-dir build -C Debug --output-on-failure`
Expected: **548 tests** green. `test_layout_geometry.cpp` (49 tests) is the guard here.

- [ ] **Step 4: CRLF and commit**

```bash
git add src/ofd/layout_path.cpp src/ofd/layout_paint.cpp src/ofd/layout_internal.hpp src/ofd/layout.cpp CMakeLists.txt
git commit -m "refactor: split path painting from the paint and clip helpers"
```

---

### Task 4: images, composites, and the end of phase 1

**Files:**
- Create: `src/ofd/layout_image.cpp`, `src/ofd/layout_composite.cpp`
- Modify: `src/ofd/layout_internal.hpp`, `src/ofd/layout.cpp`, `CMakeLists.txt:33-51`

**Interfaces:**
- Consumes: Tasks 1–3.
- Produces: `PagePainter::paint_image`, `PagePainter::paint_composite`, `PagePainter::paint_objects`; `ImageStore` in the header.

- [ ] **Step 1: Create `layout_image.cpp`** with `class ImageStore`, `read_resource`, and `add_image` as `PagePainter::paint_image`.
- [ ] **Step 2: Create `layout_composite.cpp`** with the `object_clips` / `object_boundary` / `object_ctm` / `object_has_boundary` accessors, `PagePainter::paint_objects`, `PagePainter::paint_object` (the variant dispatch), and `PagePainter::paint_composite`.
- [ ] **Step 3: Build and test**

Run: `cmake --build build --config Debug --parallel && ctest --test-dir build -C Debug --output-on-failure`
Expected: **548 tests** green, both backends. `layout.cpp` should now hold only `layout_page` and the depth constant — check it is under ~120 lines.

- [ ] **Step 4: CRLF and commit**

```bash
git add src/ofd/layout_image.cpp src/ofd/layout_composite.cpp src/ofd/layout_internal.hpp src/ofd/layout.cpp CMakeLists.txt
git commit -m "refactor: one file per object in the layout pass"
```

---

### Task 5: the switch to `schema::Page`

Atomic: `PageContent` is either the layout input everywhere or nowhere. It is one task because no intermediate state compiles.

**Files:**
- Create: `tests/schema_objects.hpp`, `tests/test_layout_resolution.cpp` (empty until Task 6; only registered with CTest in Task 6)
- Modify: `src/ofd/layout.hpp`, `src/ofd/layout_internal.hpp`, `src/ofd/layout.cpp`, `src/ofd/layout_paint.cpp`, `src/ofd/layout_text.cpp`, `src/ofd/layout_path.cpp`, `src/ofd/layout_image.cpp`, `src/ofd/layout_composite.cpp`
- Modify: `src/view/view.cpp`, `src/api/ofdview_api.cpp`
- Modify: `tests/test_layout_geometry.cpp`, `tests/test_layout_text.cpp`, `tests/test_view.cpp`, `tests/test_backend.cpp`, `tests/test_render_path.cpp`, `tests/test_color.cpp`
- Delete: `src/ofd/content.hpp`, `src/ofd/content.cpp`; remove both from `CMakeLists.txt:33-51`
- Remove from build but keep in tree: `tests/test_content.cpp` (drop from `CMakeLists.txt:86-90`; Tasks 6–9 port it, Task 10 deletes it)

**Interfaces:**
- Consumes: `schema::parse_page(pugi::xml_node, Diagnostics*)` (`src/ofd/schema/page.hpp:447`), `schema::Page`, `schema::PageObject`, `schema::Layer::block_boundary`, `schema::LayerType`, `schema::TemplateOrder`, `schema::SchemaError`.
- Produces:

```cpp
// layout.hpp
struct TemplatePage {
  const schema::Page* content{nullptr};
  PaintOrder slot{PaintOrder::Background};
};

struct LayoutInput {
  const schema::Page* content{nullptr};
  std::vector<TemplatePage> templates;   // document order of the `Template` references
  const PageInfo* page{nullptr};
  const ResourceSet* res{nullptr};
  std::function<std::vector<std::byte>(std::string_view)> fetch_entry;
};

// layout_internal.hpp
struct ResolvedPen {
  std::optional<Paint> stroke;
  std::optional<Paint> fill;
  float line_width_mm;
  CapStyle cap;
  JoinStyle join;
  float miter_limit;
  float dash_offset_mm;
  std::vector<float> dash_mm;
};
ResolvedPen resolved_pen(const schema::CT_GraphicUnit& unit, const DrawParamRes* inherited,
                         const ResourceSet* resources);
```

and on `PagePainter`:

```cpp
void paint_page(const schema::Page& page, std::optional<PaintOrder> slot);
void paint_objects(const std::vector<schema::PageObject>& objects, const Frame& frame,
                   const DrawParamRes* inherited, int depth);
void paint_object(const schema::PageObject& object, const Frame& frame,
                  const DrawParamRes* inherited, int depth);
void paint_text(const schema::TextObject& text, const Frame& frame, const DrawParamRes* inherited);
void paint_path(const schema::PathObject& path, const Frame& frame, const DrawParamRes* inherited);
void paint_image(const schema::ImageObject& image, const Frame& frame);
void paint_composite(const schema::CompositeObject& composite, const Frame& frame,
                     const DrawParamRes* inherited, int depth);
void paint_clip(const schema::CT_Clip& clip, const Frame& frame);
```

- [ ] **Step 1: Write `tests/schema_objects.hpp`** (test-only, `#pragma once`, namespace `test`):

```cpp
// Builds the schema structs the way a document would carry them, so a layout test can
// say `text.size = 3.6f` instead of assembling a CT_Text by hand.
ofd::schema::CT_Color color_of(std::string_view value);            // Value="255 0 0"
ofd::schema::TextObject text_of(std::string_view id = "1");
ofd::schema::PathObject path_of(std::string_view data, std::string_view id = "1");
ofd::schema::ImageObject image_of(std::string_view resource_id, std::string_view id = "1");
ofd::schema::Layer layer_of(std::vector<ofd::schema::PageObject> objects,
                            ofd::schema::LayerType type = ofd::schema::LayerType::Body);
ofd::schema::Page page_of(std::vector<ofd::schema::PageObject> objects);
ofd::schema::Page page_of(std::vector<ofd::schema::Layer> layers);
```

- [ ] **Step 2: `LayoutInput` and `layout_page`.** Replace the four `PageContent*` members with `content` + `templates` as declared above, and rename `paint_layers(content, slot)` to `paint_page(page, slot)`. In `layout_page`, compute the size in this order: `content->area->physical_box` width/height when positive, else the first entry of `in.templates` (document order) whose page has a positive physical box entry, else `in.page->width_mm` / `height_mm`. Width and height are decided independently. Then paint the three slots: for `slot` in Background, Body, Foreground — every `in.templates[i]` with that slot, in vector order (`paint_page(*t.content, std::nullopt)`), then the page's own layers of that slot.
- [ ] **Step 3: Move the resolution rules.** From `content.cpp` into `layout_paint.cpp` / `layout_text.cpp`, with the behaviour and comments they have today: `decode_text_escapes`, `append_codes` (X/Y carry-over, `DeltaX` run-length expansion), `read_direction_of`, `char_direction_of`, `PenStyle`/`inherited_pen`/`pen_of`/`draw_param_paint`/`object_draw_param`, `paint_of`, `clip_text_of`/`clips_of`, and `kMaxDrawParamHops`.
  `resolved_pen` returns the object-then-draw-parameter-then-default values; `resolved_pen`'s `stroke`/`fill` are the *colours*, the on/off switches stay where they are decided: `text.fill.value_or(true)` / `text.stroke.value_or(false)` for text, `path.fill.value_or(false)` / `path.stroke.value_or(true)` for a path (today's `content.cpp:291-292`, `:346`, `:356`).
- [ ] **Step 4: Rewrite the painters to read schema fields.** `paint_text` takes `schema::TextObject`; size is `text.size > 0 ? text.size : 3.5`; `HScale` clamps to `(0, 8]` else 1; directions go through the normalisers. `paint_path` takes `schema::PathObject` and `abbreviated_data`. `paint_image` takes `schema::ImageObject` (`resource_id`, `image_mask`, `alpha`) and ignores `border`. `paint_composite` takes `schema::CompositeObject`: `inline_objects` when present, else `resources->composite_unit(resource_id)->objects`, else nothing.
- [ ] **Step 5: The container walk.** `paint_objects` switches on `schema::PageObject`: a `std::shared_ptr<schema::PageBlock>` is a group — recurse into its objects with the same frame and inherited pen, `depth + 1` — and a composite goes through `paint_composite`. Skip an object whose `visible` is false. The depth constant becomes one `constexpr int kMaxContainerDepth = 64;` in `layout.cpp`, declared in the header, checked by `before_limit(depth)` the way `schema/page.cpp:346-355` does it. This deliberately replaces `kMaxCompositeDepth = 32`.
- [ ] **Step 6: `view.cpp`.** `lay_out_page` becomes: `schema::parse_page(package->page_content_xml(page0), &diagnostics)`; for each `PageTemplateRef` in `page.templates` (document order) resolve the template page with `schema::parse_page(package->template_page_xml(id), &diagnostics)` and push `TemplatePage{&template_page, slot_of(ref.z_order)}`. Keep the parsed template pages alive for the call (a `std::deque<schema::Page>` next to the loop). Delete the `inherit_page_area` call and the two dead `slot.width_mm/height_mm` lines. `load_seals` uses `schema::parse_page` too.
- [ ] **Step 7: Delete `content.*`** and swap the includes in `src/ofd/color.hpp`, `src/api/ofdview_api.cpp` (add `catch (const ofd::schema::SchemaError&)` mapping to `OFD_E_PARSE_FAILED`).
- [ ] **Step 8: Migrate the layout tests.** `test_layout_geometry.cpp`, `test_layout_text.cpp`, `test_view.cpp`, `test_backend.cpp`, `test_render_path.cpp`, `test_color.cpp`: their `TextObject`/`PathObject`/`ImageObject`/`PageContent` constructions become `test::text_of`/`path_of`/`image_of`/`page_of`, `size_mm` → `size`, paints become `color_of("...")`, and `layout_objects(...)` builds a `schema::Page`. Assertions stay as they are.
- [ ] **Step 9: Build and test**

Run: `cmake --build build --config Debug --parallel && ctest --test-dir build -C Debug --output-on-failure`
Expected: build clean; both suites green; **487 tests** (548 − 61). A migrated layout test that fails is a refactor bug: fix the painter, not the expectation.

- [ ] **Step 10: keep `tests/test_content.cpp` in the tree but out of the build.** Do not delete it: Tasks 6–9 read it as the source of the assertions. Add one line at the top of the file: `// Not built: ported to tests/test_layout_resolution.cpp by tasks 6-9 (see the plan).` Task 10 deletes it.
- [ ] **Step 11: CRLF and commit**

```bash
git add -A src/ofd src/view src/api tests CMakeLists.txt
git commit -m "refactor: layout reads the schema model instead of a copy of it"
```

---

### Task 6: port — text decoding, advances and directions

**Files:**
- Create: `tests/test_layout_resolution.cpp`
- Modify: `CMakeLists.txt:86-90` (register the file)
- Read: `tests/test_content.cpp` (source of the assertions)

**Interfaces:**
- Consumes: Task 5's painters and `tests/schema_objects.hpp`.
- Produces: nothing the next tasks use.

Port these tests as display-list assertions (`GlyphRunItem`): `content_parses_text_object`, `content_text_deltax_list_parsed`, `content_parses_multiple_textcodes`, `content_textcode_takes_the_x_and_y_it_leaves_out`, `content_expands_run_length_deltas`, `content_textcode_decodes_the_escapes_the_standard_writes`, `content_keeps_the_spaces_around_a_text_code`, `content_parses_read_and_char_direction`, `content_reads_text_hscale`, `content_reads_text_weight_and_italic`, `content_parses_the_glyphs_a_cgtransform_names`, `content_cgtransform_defaults_and_glyph_counts`, `content_cgtransform_belongs_to_the_textcode_it_precedes`, `content_drops_a_cgtransform_it_cannot_read`. Name them `resolution_*` (`resolution_textcode_takes_the_x_and_y_it_leaves_out`, …).

- [ ] **Step 1: Write the ported tests.** Each keeps the XML of the original where the point is a document spelling; otherwise it builds with `test::text_of`. Assertions move from `page.layers[0].objects[0]`'s fields to the `GlyphRunItem`s: `utf8`, `origin_x/y`, `size_dip`, `hscale`, `weight`, `bold`, `italic`, `advances_dip`, `offsets_y_dip`, `advances_are_absolute`, `turn`, `sideways`, `glyph_ids`, `glyph_at`.
- [ ] **Step 2: Add the Review Focus 4 test** — `resolution_hscale_out_of_range_is_one`: two text objects, `hscale = 0` and `hscale = 9`, both yield `run->hscale == 1.0f`.
- [ ] **Step 3: Run the new file**

Run: `./build/Debug/ofdview_tests.exe --filter resolution_` (after `cmake --build build --config Debug --parallel`)
Expected: every ported test passes. A failure is a Task 5 bug: fix the painter.

- [ ] **Step 4: Full suite, CRLF, commit**

```bash
cmake --build build --config Debug --parallel && ctest --test-dir build -C Debug --output-on-failure
git add tests/test_layout_resolution.cpp CMakeLists.txt
git commit -m "test: cover text decoding, advances and directions from the layout side"
```

---

### Task 7: port — pens, draw parameters, colours and gradients

**Files:**
- Modify: `tests/test_layout_resolution.cpp`

**Interfaces:** consumes Task 5/6 only.

Port: `content_path_without_a_colour_is_stroked_in_the_default_ink`, `content_fills_a_path_only_when_it_asks_to_be_filled`, `content_pen_style_comes_from_the_object_then_its_draw_param`, `content_draw_param_relative_supplies_what_is_unset`, `content_path_takes_its_colours_from_the_draw_param`, `content_resolves_drawparam_reference`, `content_reads_the_standard_drawparam_attribute`, `content_text_takes_the_colour_of_the_layer_draw_param`, `content_reads_a_colour_alpha`, `content_parses_hex_component_colours`, `content_scales_eight_bit_colour_components`, `content_reads_a_one_component_colour_as_gray`, `content_reads_colour_child_elements`, `content_paints_the_palette_colour_a_colour_space_declares`, `content_palette_index_survives_an_unreadable_entry`, `content_paints_a_hex_palette_entry_as_the_generator_wrote_it`, `content_parses_an_axial_gradient`, `content_parses_a_radial_gradient`, `content_distributes_gradient_stops_that_have_no_position`, `content_drops_a_gradient_it_cannot_read`, `content_reads_the_even_odd_fill_rule`.

- [ ] **Step 1:** port them against `PathItem` (`fill`, `stroke`, `fill_gradient`, `stroke_gradient`, `stroke_width_dip`, `dash`, `cap`, `join`, `miter_limit`, `even_odd`) and `DisplayList::gradients`, keeping the `DrawParam`/`ColorSpace` resources the originals build.
- [ ] **Step 2:** run `--filter resolution_`; expected all pass, and specifically `resolution_pen_style_comes_from_the_object_then_its_draw_param` (object beats parameter beats default).
- [ ] **Step 3:** full suite, CRLF, commit — `test: cover paints, pens and gradients from the layout side`.

---

### Task 8: port — clips, boundaries, hollow text, images

**Files:** modify `tests/test_layout_resolution.cpp`.

Port: `content_parses_object_clips`, `content_parses_object_clips_written_as_path_objects`, `content_parses_a_hollow_text_object`, `content_reads_the_pen_a_hollow_text_is_stroked_with`, `content_tells_a_written_boundary_from_a_missing_one`, `content_keeps_a_written_boundary_it_could_not_read`, `content_parses_object_boundary`, `content_parses_image_object`, `content_parses_an_image_mask`, `content_parses_layer_type_and_image_alpha`, `content_skips_objects_marked_invisible`, `content_parses_nested_pageblock_layers`, `content_collects_objects_nested_inside_a_layer_pageblock`, `content_nested_page_block_without_boundary_keeps_the_outer_clip`, `content_parses_path_object_data`, `content_reads_abbreviated_data_element`.

- [ ] **Step 1:** port them against `ClipItem`/`ClipPopItem` pairing, `ImageItem` (`dest_*`, `transform`, `image_index`, `mask_index`, `opacity`), `PathItem`/`GlyphRunItem` for the hollow text, and `DisplayList::images`.
- [ ] **Step 2: Review Focus 2** — `resolution_text_clip_without_size_stays_empty`: a `Text` clip area with no `Size` produces a `ClipItem` whose `texts[0].size_dip == 0.0f` (today's behaviour, preserved on purpose; the spec records it as a likely bug).
- [ ] **Step 3:** run `--filter resolution_`, then the full suite; CRLF; commit — `test: cover clips, boundaries and images from the layout side`.

---

### Task 9: port — page size, templates, composites, nesting, diagnostics

**Files:** modify `tests/test_layout_resolution.cpp`, `tests/test_schema_page.cpp`, `tests/test_view.cpp`.

Port: `content_page_area_with_an_origin_keeps_its_own_size`, `content_page_area_falls_back_to_its_template_then_the_document`, `content_parses_template_references`, `content_composite_draws_the_resource_the_standard_names`, `content_bounds_container_nesting`, `content_bounds_the_pattern_in_colour_cycle`, `content_tolerates_unknown_objects`, `content_rejects_wrong_root`, `content_diagnostics_name_the_element_that_was_not_read`, `content_reads_an_image_border_as_the_standard_writes_it`, `content_diagnostics_*` (all that remain).

- [ ] **Step 1:** the parse-only ones (`content_rejects_wrong_root` — three cases, `content_tolerates_unknown_objects`, `content_bounds_container_nesting`, `content_bounds_the_pattern_in_colour_cycle`, `content_parses_template_references`) move to `tests/test_schema_page.cpp` asserting on `schema::parse_page` and `SchemaError`. Check first whether an equivalent exists there; if it does, do not write a second one, and record in the plan's port log that it was already covered.
- [ ] **Step 2: Review Focus 1** — `resolution_page_area_comes_from_the_first_template_in_document_order`: a page with no `Area` and two templates, Body first with a 100 mm width and Background second with 200 mm. Expect `list.width_dip == mm_to_dip(100)`.
- [ ] **Step 3: Review Focus 3** — `resolution_composite_resource_cycle_stays_bounded`: a `CompositeGraphicUnit` whose objects include a composite naming the same unit. Expect a returned list and no crash, with the items stopping at the depth bound.
- [ ] **Step 4: Review Focus 5** — `view_open_reports_a_page_that_is_not_a_page` in `test_view.cpp`: a package whose Document.xml points at a `Content.xml` that is not `ofd:Page`; `ofd_view_open` returns `OFD_E_PARSE_FAILED` and `ofd_view_last_error` is not empty.
- [ ] **Step 5:** run `--filter resolution_`, the full suite, then CRLF and commit — `test: cover page size, templates and containers from the layout side`.

---

### Task 10: sweep

**Files:** delete `tests/test_content.cpp`; remove it from `CMakeLists.txt`; any skip left in the port log.

- [ ] **Step 1: Port log.** List the 61 `TEST(` names of `tests/test_content.cpp` and, for each, the `resolution_*`/`schema_*` test that covers it, or the existing test that already did. Any row without an answer is unfinished: write the test.
- [ ] **Step 2:** delete the file, rebuild, run both suites.

Run: `cmake --build build --config Debug --parallel && ctest --test-dir build -C Debug --output-on-failure`
Expected: green, and the printed count matches the port log's total.

- [ ] **Step 3: Fresh out-of-tree check** (catches a stale include that the incremental build hides):

```bash
cmake -S . -B build-check -G "Visual Studio 18 2026" -A x64
cmake --build build-check --config Debug --parallel
ctest --test-dir build-check -C Debug --output-on-failure
rm -rf build-check
```

Expected: same green result, and `grep -rn "content.hpp" src tests` returns nothing.

- [ ] **Step 4: CRLF, commit** — `chore: drop the content tests the layout tests replaced`.

---

## Self-review

- **Spec coverage**: `LayoutInput` (Task 5 step 2), `PagePainter` methods (Tasks 1–4), resolution move (step 3), schema field reads (step 4), container walk and depth (step 5), `view.cpp` (step 6), `SchemaError` (step 7), test migration (steps 1, 8, Tasks 6–10), the spec's three deliberate differences (step 5, step 6, step 7). The spec's "throwaway diff harness" is optional and not a task.
- **Type consistency**: `TemplatePage{content, slot}`, `LayoutInput{templates}`, `resolved_pen`, `DecodedCode`, `paint_page(page, slot)` are used with the same names in Tasks 5–9.
- **Review Focus**: five lines, five tests: Task 9 (1, 3, 5), Task 8 (2), Task 6 (4).
