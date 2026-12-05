# The OFD Schema Model Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Put the OFD standard between the XML and the renderer: an object model mirroring `docs/OFD-Schema/*.xsd`, a parser that builds a typed document tree with diagnostics, and a resolver that is the only place rendering semantics live.

**Architecture:** New `src/ofd/schema/` layer (model + parse, no rendering knowledge). The existing `resources.cpp`, `content.cpp`, `package.cpp` and `signature.cpp` become resolvers from that tree into `ResourceSet`/`PageContent`/`PageInfo`/`SealStamp`. `layout.cpp`, the display list and both backends are untouched.

**Tech Stack:** C++20, MSVC `/W4 /WX`, pugixml 1.14 (vendored), the project's own test harness (`tests/test_framework.hpp`), CMake 3.28.

**Spec:** `docs/superpowers/specs/2026-12-05-ofd-schema-model-design.md`

## Global Constraints

- The standard is `docs/OFD-Schema/*.xsd` plus `docs/OFD-Schema/OFD 标准规范.pdf`; where they disagree the XSD wins and the conflict is a comment at the default (the one known: `Alpha`, XSD default 255 vs 表 34's 0).
- Nothing under `src/ofd` may include Windows headers. Sources are ASCII. Internal text is UTF-8.
- Every new file is added to `CMakeLists.txt` (library sources to the `ofdview` target, test translation units to `ofdview_tests`).
- Schema types live in `namespace ofd::schema`, reuse `ofd::BBox`, `ofd::Matrix`, `ofd::Pos`, `ofd::CapStyle`, `ofd::JoinStyle` from `src/ofd/types.hpp`, and keep the XSD names (`CT_Text`, `CT_Path`, `TextObject`, `Page`, ...).
- Geometry is `float`; `xs:double` maps to `float` (spec: schema model, float).
- A schema field is `std::optional<T>` when absence is meaningful (inheritance, written-vs-absent); it is a plain `T` with the XSD default when it is not (spec: schema model, optional vs default).
- An ID is read with `attr_string`, not `require_*`: a clip area's `PathObject` and many real objects leave `ID` out, and no render depends on it. A `Boundary` is `std::optional<BBox>` for the same reason (`content.hpp` already distinguishes written from absent).
- Parsers never throw for a value they cannot read: they record one `Diagnostic` and return `std::nullopt`.
- Every compat alias the current parser honours stays honoured and records `Severity::Legacy`.
- No public API change: `include/ofdview/*` and the existing `ofd::` function signatures stay as they are apart from additive `Diagnostics*` overloads.
- Build: `cmake --build build --config Debug --parallel`. One case: `./build/Debug/ofdview_tests.exe --filter <substring>`. Whole suite: `ctest --test-dir build -C Debug --output-on-failure`.
- Commit messages follow the repo's style: `feat: ...` / `fix: ...` / `docs: ...`, lowercase, no trailing period.

## Review Focus

- `PhysicalBox` is `x y w h` (表 2), not `x0 y0 x1 y1`: a page area with a non-zero origin must still be its own width and height, in `Package::pages()` and in `PageContent::width_mm/height_mm`.
- A `CompositeObject` whose content the standard puts in a `CompositeGraphicUnit` resource must draw that resource's content, not nothing.
- A `CT_Color` that selects a palette entry (`Index` in a declared `ColorSpace`) must paint that entry's colour, and a channel is an integer in `[0, 2^BPC-1]`, not a 0..1 fraction guessed from its size.
- Gradient stops with no `Position` are distributed across the empty intervals (8.3.4.2: two stops are `0, 1.0`, three are `0, 0.5, 1.0`), not all placed at 0.
- Page-area precedence (表 12): page `Area`, else the referenced template page's `Area`, else `CommonData/PageArea`.
- A compatibility alias must still parse exactly as it does today (`DrawParamID`, `Data`, `FillColor`/`StrokeColor`/`Color` as attributes, `Rule="EvenOdd"`, clip `Area/Path`, `PageBlock@Boundary`), because real generators write them and the 49 existing content cases pin them.

---

### Task 1: The read layer and its diagnostics

**Files:**
- Create: `src/ofd/schema/read.hpp`, `src/ofd/schema/read.cpp`
- Modify: `src/ofd/types.hpp` (add `Pos`)
- Test: `tests/test_schema_read.cpp`
- Modify: `CMakeLists.txt`

**Interfaces:**
- Produces (used by every later task):
  - `struct Pos { float x{0}; float y{0}; };` in `ofd/types.hpp`
  - `struct Diagnostic { enum class Severity { Legacy, Warning, Error }; Severity severity; std::string path; std::string message; };`
  - `class Diagnostics { public: void add(Diagnostic::Severity, std::string path, std::string message); const std::vector<Diagnostic>& entries() const noexcept; std::size_t count(Diagnostic::Severity) const noexcept; bool empty() const noexcept; static constexpr std::size_t kLimit = 64; };`
  - `struct Ctx { std::string_view ns{xml::kOfdNs}; Diagnostics* diagnostics{nullptr}; std::string path; };`
  - `Ctx child_ctx(const Ctx& parent, std::string_view element, std::size_t index = 0);` — appends `/element` or `/element[index]`; `index == 0` means no index.
  - `std::optional<std::string_view> raw_attr(const Ctx&, pugi::xml_node, std::string_view name);`
  - `std::optional<std::string> attr_string(...);` `std::optional<float> attr_real(...);` `std::optional<int> attr_int(...);` `std::optional<bool> attr_bool(...);`
  - `std::optional<BBox> attr_box(...);` `std::optional<Matrix> attr_matrix(...);` `std::optional<Pos> attr_pos(...);` `std::optional<std::vector<float>> attr_array(...);`
  - `std::optional<T> require_string/require_real/require_int/require_ref(...)` — like `attr_*` but records `Severity::Error` when the attribute is absent.
  - `std::string element_text(const Ctx&, pugi::xml_node);` (trimmed) and `element_text_exact(...)` (whitespace kept).
  - `pugi::xml_node child(const Ctx&, pugi::xml_node, std::string_view local);` and `std::vector<pugi::xml_node> children(const Ctx&, pugi::xml_node, std::string_view local);`
  - `bool is_ofd_element(pugi::xml_node, std::string_view local);`
  - `struct SchemaError : std::runtime_error { using std::runtime_error::runtime_error; };`

- [ ] **Step 1: Write the failing tests**

`tests/test_schema_read.cpp` starts with this fixture, so every case below reads as one line:

```cpp
namespace {
// Parses `xml` into `doc` and hands back the root as a node whose Ctx path is the shape a
// diagnostic must name.
struct Fixture {
  pugi::xml_document doc;
  ofd::schema::Diagnostics diagnostics;
  ofd::schema::Ctx ctx{ofd::xml::kOfdNs, &diagnostics, "Page/Content/Layer/PathObject"};
  pugi::xml_node node;
  explicit Fixture(std::string_view xml) {
    ofd::xml::load(doc, ofd::test::as_bytes(xml), nullptr);
    node = doc.first_child();
  }
};
}  // namespace

TEST(schema_read_box_is_x_y_w_h) {
  // Boundary="10 20 30 40" reads as x=10 y=20 w=30 h=40 -- 表 2.
  Fixture f("<ofd:PathObject xmlns:ofd=\"http://www.ofdspec.org/2016\" Boundary=\"10 20 30 40\"/>");
  const std::optional<ofd::BBox> box = ofd::schema::attr_box(f.ctx, f.node, "Boundary");
  REQUIRE(box.has_value());
  CHECK_EQ(box->x, 10.0f); CHECK_EQ(box->y, 20.0f);
  CHECK_EQ(box->w, 30.0f); CHECK_EQ(box->h, 40.0f);
}

TEST(schema_read_box_rejects_four_short_or_dirty_and_reports_the_path) {
  Fixture f("<ofd:PathObject xmlns:ofd=\"http://www.ofdspec.org/2016\" Boundary=\"1 2 3\"/>");
  CHECK(!ofd::schema::attr_box(f.ctx, f.node, "Boundary").has_value());
  CHECK_EQ(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Warning), 1u);
  CHECK_EQ(f.diagnostics.entries().front().path,
           std::string("Page/Content/Layer/PathObject@Boundary"));
}

TEST(schema_read_matrix_is_six_numbers) {
  // CTM="0 -1 1 0 0 18.944" -> a=0 b=-1 c=1 d=0 e=0 f=18.944f; "1 0 0" -> nullopt + Warning.
}

TEST(schema_read_array_splits_on_spaces_and_commas_with_a_legacy_diagnostic) {
  // "1.6, 1.6, 3.2" -> {1.6f, 1.6f, 3.2f};
  // count(Severity::Legacy) == 1, count(Warning) == 0.
}

TEST(schema_read_bool_accepts_schema_spellings) {
  // "true"/"1"/"TRUE" -> true; "false"/"0" -> false; "yes" -> nullopt + Warning.
}

TEST(schema_read_missing_required_attribute_is_an_error) {
  // require_int on a node with no "Font": nullopt and count(Error) == 1.
}

TEST(schema_read_diagnostics_are_capped) {
  // 200 bad attributes on one node: entries().size() == kLimit + 1, the last message
  // says "and 200 more", and count(Warning) counts the kept ones.
}
```

- [ ] **Step 2: Run the tests to verify they fail**

Run: `cmake --build build --config Debug --parallel` — expected: compile error, `ofd/schema/read.hpp` not found.

- [ ] **Step 3: Implement `types.hpp`'s `Pos` and `schema/read.hpp` / `read.cpp`**

`attr_array` accepts spaces and commas, one `Legacy` diagnostic per value that used a comma. `attr_box` needs exactly 4 numbers, `attr_matrix` exactly 6, `attr_pos` exactly 2. `attr_bool` accepts `true/false/1/0` case-insensitively. Diagnostics keep the first `kLimit` entries and then store one extra entry `"and N more"`; `count()` counts only the typed entries it kept.

- [ ] **Step 4: Add the files to `CMakeLists.txt`**

`src/ofd/schema/read.cpp` to the `ofdview` sources; `tests/test_schema_read.cpp` to `ofdview_tests`.

- [ ] **Step 5: Run the tests to verify they pass**

Run: `cmake --build build --config Debug --parallel` then `./build/Debug/ofdview_tests.exe --filter schema_read` — expected: all `schema_read_*` pass.

- [ ] **Step 6: Commit**

```bash
git add src/ofd/types.hpp src/ofd/schema/read.hpp src/ofd/schema/read.cpp tests/test_schema_read.cpp CMakeLists.txt
git commit -m "feat: read OFD attributes into typed values with diagnostics"
```

---

### Task 2: Page schema -- colours, gradients and the graphic unit

**Files:**
- Create: `src/ofd/schema/page.hpp`, `src/ofd/schema/page.cpp`
- Test: `tests/test_schema_page.cpp`
- Modify: `CMakeLists.txt`

**Interfaces:**
- Consumes: Task 1's `Ctx`, `Diagnostic`, `Diagnostics`, readers.
- Produces (`ofd::schema`, mirroring `Page.xsd`):
  - Enums: `LayerType { Body, Background, Foreground, Custom }`, `FillRule { NonZero, EvenOdd }`, `MapType { Direct, Repeat, Reflect }`, `TemplateOrder { Background, Foreground }`. `CT_Pattern` and its `ReflectMethod`/`RelativeTo` enums belong to Task 3, because a pattern holds a `CT_PageBlock`.
  - `struct GradientStop { std::optional<float> position; CT_Color color; };` — absent `Position` stays absent; the resolver distributes it (8.3.4.2).
  - `struct CT_Color { std::optional<std::vector<float>> value; std::optional<int> index; std::optional<std::string> color_space; int alpha{255}; std::optional<CT_AxialShd> axial; std::optional<CT_RadialShd> radial; std::optional<CT_GouraudShd> gouraud; std::optional<CT_LaGouraudShd> la_gouraud; std::optional<std::shared_ptr<CT_Pattern>> pattern; };` — `CT_Pattern` is forward-declared here and defined in Task 3; a shared pointer keeps the header acyclic, and the pattern is shared because a colour may be copied around.
  - `struct CT_AxialShd { std::vector<GradientStop> stops; MapType map_type{MapType::Direct}; std::optional<float> map_unit; int extend{0}; Pos start_point; Pos end_point; };`
  - `struct CT_RadialShd { std::vector<GradientStop> stops; MapType map_type{MapType::Direct}; std::optional<float> map_unit; float eccentricity{0}; float angle{0}; Pos start_point; float start_radius{0}; Pos end_point; float end_radius{0}; int extend{0}; };`
  - `struct GouraudPoint { float x{0}; float y{0}; int edge_flag{0}; CT_Color color; };`
  - `struct CT_GouraudShd { std::vector<GouraudPoint> points; std::optional<CT_Color> back_color; std::optional<int> extend; };`
  - `struct CT_LaGouraudShd { std::vector<GouraudPoint> points; std::optional<CT_Color> back_color; int vertices_per_row{0}; std::optional<int> extend; };`
  - `struct CT_GraphicUnit { BBox boundary; std::optional<std::string> name; bool visible{true}; std::optional<Matrix> ctm; std::optional<std::string> draw_param; std::optional<float> line_width; std::optional<CapStyle> cap; std::optional<JoinStyle> join; std::optional<float> miter_limit; std::optional<float> dash_offset; std::optional<std::vector<float>> dash_pattern; int alpha{255}; };` — pen fields stay optional (a draw parameter may supply them); `clips` and `actions` are added by Task 3.
  - Parsers: `CT_Color read_color(const Ctx&, pugi::xml_node color_element);`, `std::optional<CT_Color> read_color_child(const Ctx&, pugi::xml_node parent, std::string_view local);` (child element, or the same-named attribute as a `Legacy` alias), `CT_GraphicUnit read_graphic_unit(const Ctx&, pugi::xml_node);`.

- [ ] **Step 1: Write the failing tests**

Use the same `Fixture` helper as Task 1 (copy it into `test_schema_page.cpp`; the two files are separate translation units).

```cpp
TEST(schema_page_color_reads_value_and_alpha) {
  // <FillColor Value="156 82 35" Alpha="128"/> -> value {156,82,35}, alpha 128.
}

TEST(schema_page_color_reads_a_palette_index) {
  // <FillColor Index="3" ColorSpace="5"/> -> index 3, color_space "5", value nullopt.
}

TEST(schema_page_color_reads_an_axial_gradient_with_stops) {
  // <FillColor><AxialShd StartPoint="0 0" EndPoint="10 0" Extend="1">
  //   <Segment Position="0"><Color Value="255 0 0"/></Segment>
  //   <Segment><Color Value="0 0 255"/></Segment></AxialShd></FillColor>
  // -> axial set, 2 stops, stops[0].position == 0.0f, stops[1].position == nullopt
  //    (distributing absent positions is the resolver's job, 8.3.4.2).
}

TEST(schema_page_color_reads_a_radial_gradient_radius) {
  // StartPoint/EndPoint/StartRadius/EndRadius/Eccentricity/Angle read; two stops required.
}

TEST(schema_page_color_takes_an_attribute_spelling_as_legacy) {
  // PathObject FillColor="255 0 0" with no child -> CT_Color value {255,0,0}, 1 Legacy.
}

TEST(schema_page_graphic_unit_keeps_pen_fields_optional) {
  // Boundary="1 2 3 4" LineWidth="0.9" Cap="Round" Join="Bevel" MiterLimit="7"
  // DashOffset="1" DashPattern="2 3" Alpha="10" Visible="false" Name="n" CTM="1 0 0 1 5 5"
  // -> every field read; line_width 0.9f, cap Round, join Bevel, alpha 10, visible false.
}

TEST(schema_page_graphic_unit_leaves_an_absent_pen_field_unset) {
  // Boundary only -> line_width/cap/join/miter_limit/dash_offset/dash_pattern nullopt,
  // alpha 255, visible true.
}

TEST(schema_page_graphic_unit_reads_drawparamid_as_legacy) { /* draw_param set, 1 Legacy */ }
```

A written-vs-absent `Boundary` is a field of the object wrappers Task 3 adds (`has_boundary`), not of `CT_GraphicUnit`.

- [ ] **Step 2: Run the tests to verify they fail**

Run: `cmake --build build --config Debug --parallel` — expected: compile error, `ofd/schema/page.hpp` not found.

- [ ] **Step 3: Implement `schema/page.hpp` / `page.cpp`**

Follow `Page.xsd` field for field. `read_color` reads `Value`, `Index`, `ColorSpace`, `Alpha` (default 255) and the five complex-colour children. A gradient needs at least two `Segment`s; fewer is a `Warning` and the gradient child is dropped. A `Segment` whose `Color` cannot be read is dropped, and the gradient it leaves with fewer than two stops is dropped too.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `cmake --build build --config Debug --parallel` then `./build/Debug/ofdview_tests.exe --filter schema_page`.

- [ ] **Step 5: Commit**

```bash
git add src/ofd/schema/page.hpp src/ofd/schema/page.cpp tests/test_schema_page.cpp CMakeLists.txt
git commit -m "feat: model CT_Color, the gradients and CT_GraphicUnit"
```

---

### Task 3: Page schema -- objects, clips, layers and the page root

**Files:**
- Modify: `src/ofd/schema/page.hpp`, `src/ofd/schema/page.cpp`
- Modify: `tests/test_schema_page.cpp`

**Interfaces:**
- Consumes: Task 2's `CT_GraphicUnit`, `CT_Color`, `CT_Pattern`.
- Produces:
  - `struct CT_Dest`, `CT_Region` (a `variant` of `Move`/`Line`/`QuadraticBezier`/`CubicBezier`/`Arc`/`Close`), `CT_Action`, and `struct CT_PageArea { BBox physical_box; std::optional<BBox> application_box, content_box, bleed_box; };`
  - `struct CT_TextCode { std::string text; std::optional<float> x, y; std::optional<std::vector<float>> delta_x, delta_y; };`
  - `struct CT_CGTransform { int code_position{0}; int code_count{1}; int glyph_count{1}; std::vector<std::uint16_t> glyphs; int code_index{0}; };`
  - `struct CT_Text : CT_GraphicUnit { std::optional<std::string> font; float size{0}; std::optional<bool> stroke; std::optional<bool> fill; float hscale{1.0f}; int read_direction{0}; int char_direction{0}; int weight{400}; bool italic{false}; std::optional<CT_Color> fill_color, stroke_color; std::vector<CT_CGTransform> transforms; std::vector<CT_TextCode> codes; };` — switches stay optional so the resolver can decide "not written" vs "written false"; `font` and `size` are `require_*`.
  - `struct CT_Path : CT_GraphicUnit { std::optional<bool> stroke; std::optional<bool> fill; FillRule rule{FillRule::NonZero}; std::optional<CT_Color> stroke_color, fill_color; std::string abbreviated_data; };`
  - `struct Border { float line_width{0.353f}; float horizonal_corner_radius{0}; float vertical_corner_radius{0}; float dash_offset{0}; std::optional<std::vector<float>> dash_pattern; std::optional<CT_Color> color; };`
  - `struct CT_Image : CT_GraphicUnit { std::optional<std::string> resource_id, substitution, image_mask; std::optional<Border> border; };`
  - `struct CT_Pattern { float width; float height; std::optional<float> x_step, y_step; ReflectMethod reflect{ReflectMethod::Normal}; RelativeTo relative_to{RelativeTo::Object}; std::optional<Matrix> ctm; std::optional<std::string> thumbnail; std::shared_ptr<CT_PageBlock> cell_content; };` with `enum class ReflectMethod { Normal, Row, Column, RowAndColumn };` and `enum class RelativeTo { Page, Object };`. `CT_Color::pattern` becomes a value-holding `std::optional<CT_Pattern>` in this task (`page.hpp` is edited; `CT_Color` itself does not change otherwise).
  - `struct CT_Composite;` and `using PageObject = std::variant<TextObject, PathObject, ImageObject, CompositeObject, PageBlock>;`
  - `struct CT_PageBlock { std::vector<PageObject> objects; };`
  - `struct TextObject : CT_Text { std::optional<std::string> id; bool has_boundary{false}; };` and the same two additions on `PathObject`, `ImageObject`, `CompositeObject` (`inline_objects`), and `struct PageBlock : CT_PageBlock { std::optional<std::string> id; std::optional<BBox> boundary; };` (`boundary` is the `PageBlock@Boundary` compat alias, 表 16 gives a page block none).
  - `struct ClipArea { std::optional<std::string> draw_param; std::optional<Matrix> ctm; std::variant<std::monostate, PathObject, CT_Text> content; };` and `struct CT_Clip { std::vector<ClipArea> areas; };` — `CT_GraphicUnit` gains `std::vector<CT_Clip> clips; std::vector<CT_Action> actions;` in this task.
  - `struct PageTemplateRef { std::string template_id; TemplateOrder z_order{TemplateOrder::Background}; };`
  - `struct Layer : CT_Layer { std::optional<std::string> id; };` with `struct CT_Layer : CT_PageBlock { LayerType type{LayerType::Body}; std::optional<std::string> draw_param; };`
  - `struct Page { std::vector<PageTemplateRef> templates; std::vector<std::string> page_res; std::optional<CT_PageArea> area; std::vector<Layer> layers; std::vector<CT_Action> actions; };`
  - `Page parse_page(const Ctx&, pugi::xml_node root, Diagnostics* diagnostics = nullptr);` — throws `SchemaError` when the root is not `Page`.

- [ ] **Step 1: Write the failing tests** (append to `tests/test_schema_page.cpp`)

```cpp
TEST(schema_page_parses_text_object_with_codes_and_transforms) {
  // Font="10" Size="3.5" Boundary="1 2 3 4" Weight="700" Italic="true"
  // ReadDirection="1" CharDirection="90" HScale="0.8" Stroke="true" Fill="false"
  // <CGTransform CodePosition="1" CodeCount="3" GlyphCount="1"><Glyphs>511</Glyphs></CGTransform>
  // <TextCode X="0" Y="2.7" DeltaX="1 2">abc</TextCode>
  // -> font "10", size 3.5, weight 700, italic, read_direction 1 (stored as written; the
  //    resolver maps 1 to 90), char_direction 90, hscale 0.8, transforms[0].glyphs {511},
  //    codes[0].delta_x {1,2}, code_index 0, has_boundary true.
}

TEST(schema_page_parses_path_object_with_abbreviated_data) {
  // <AbbreviatedData>M 0 0 L 1 1</AbbreviatedData> -> abbreviated_data "M 0 0 L 1 1";
  // Fill="true" with a FillColor child; stroke nullopt (not written).
}

TEST(schema_page_path_reads_the_data_attribute_as_legacy) {
  // Data="M 0 0 L 1 1" and no AbbreviatedData -> abbreviated_data set, 1 Legacy.
}

TEST(schema_page_parses_image_object_with_border) {
  // ResourceID="3" Substitution="4" ImageMask="5"
  // <Border LineWidth="0.5" HorizonalCornerRadius="1"><BorderColor Value="255 0 0"/></Border>
  // -> all three ids, border->line_width 0.5f, border->horizonal_corner_radius 1.0f, colour red.
}

TEST(schema_page_reads_a_composite_inline_and_its_resource_id) {
  // ResourceID="9" plus a nested TextObject -> inline_objects.size() == 1.
}

TEST(schema_page_parses_clip_areas_as_pathobject_text_and_legacy_path) {
  // <Clips><Clip><Area CTM="1 0 0 1 2 2"><PathObject Boundary="0 0 5 5" Data="M 0 0 L 5 5"/>
  //   </Area><Area><Text Font="1" Size="3" Boundary="0 0 5 5">
  //   <TextCode X="0" Y="2">A</TextCode></Text></Area></Clip></Clips>
  // -> clips[0].areas.size() == 2, get<PathObject> on area 0, get<CT_Text> on area 1,
  //    area 0 ctm set. A second file with <Path .../> in the area parses too, 1 Legacy.
}

TEST(schema_page_layer_keeps_its_type_and_draw_param) {
  // <Layer ID="1" Type="Background" DrawParam="2"> -> type Background, id "1", draw_param "2".
}

TEST(schema_page_parses_nested_page_blocks) { /* Layer > PageBlock > PageBlock > TextObject */ }

TEST(schema_page_reads_page_area_as_x_y_w_h) {
  // <Area><PhysicalBox>10 20 100 50</PhysicalBox><ContentBox>0 0 1 1</ContentBox></Area>
  // -> physical_box {10,20,100,50}.
}

TEST(schema_page_reads_template_references_and_zorder_body_as_legacy) {
  // <Template TemplateID="2" ZOrder="Foreground"/> -> Foreground;
  // <Template TemplateID="3" ZOrder="Body"/> -> Body + 1 Legacy (the schema lists Background and
  // Foreground only; the resolver paints Body with the body, as the pre-change reader did).
}

TEST(schema_page_rejects_wrong_root) { /* parse_page on <ofd:Res/> throws SchemaError. */ }

TEST(schema_page_keeps_unknown_objects_as_a_warning) {
  // <ofd:UnknownObject/> inside a layer -> not in objects, 1 Warning naming its path.
}
```

- [ ] **Step 2: Run the tests to verify they fail**

Run: `./build/Debug/ofdview_tests.exe --filter schema_page` — expected: compile error (types not declared).

- [ ] **Step 3: Implement the object, clip, layer and page parsers**

Mirror `Page.xsd`: `CT_PageBlock` is a `choice` of the five object elements; a `PageBlock` and a `CompositeObject` descend (bounded at 64 levels, one `Error` when the bound is reached); an unknown element inside a block is a `Warning`. `TextCode` keeps its text exactly and reads `X`/`Y`/`DeltaX`/`DeltaY` as written (the "absent X takes the previous X" rule is the resolver's, 表 46). `CT_Text`'s `CGTransform`s stay in document order; the resolver attaches each to the `TextCode` it precedes.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `cmake --build build --config Debug --parallel` then `./build/Debug/ofdview_tests.exe --filter schema_page`.

- [ ] **Step 5: Commit**

```bash
git add src/ofd/schema/page.hpp src/ofd/schema/page.cpp tests/test_schema_page.cpp
git commit -m "feat: model the page objects, clips, layers and the Page root"
```

---

### Task 4: Res schema

**Files:**
- Create: `src/ofd/schema/res.hpp`, `src/ofd/schema/res.cpp`
- Test: `tests/test_schema_res.cpp`
- Modify: `CMakeLists.txt`

**Interfaces:**
- Consumes: Task 1 readers, Task 3 `CT_PageBlock`.
- Produces:
  - `struct CT_ColorSpace { std::string type; int bits_per_component{8}; std::optional<std::string> profile; std::vector<std::vector<float>> palette; std::string id; };`
  - `struct CT_DrawParam { std::optional<std::string> relative; std::optional<float> line_width; std::optional<JoinStyle> join; std::optional<CapStyle> cap; std::optional<float> dash_offset; std::optional<std::vector<float>> dash_pattern; std::optional<float> miter_limit; std::optional<CT_Color> fill_color, stroke_color; std::string id; };`
  - `struct CT_Font { std::string font_name; std::optional<std::string> family_name; std::string charset{"unicode"}; bool italic{false}; bool bold{false}; bool serif{false}; bool fixed_width{false}; std::optional<std::string> font_file; std::string id; };`
  - `struct CT_MultiMedia { std::string type; std::optional<std::string> format; std::string media_file; std::string id; };`
  - `struct CT_VectorG { float width{0}; float height{0}; std::optional<std::string> thumbnail, substitution; CT_PageBlock content; std::string id; };`
  - `struct Res { std::string base_loc; std::vector<CT_ColorSpace> color_spaces; std::vector<CT_DrawParam> draw_params; std::vector<CT_Font> fonts; std::vector<CT_MultiMedia> multimedias; std::vector<CT_VectorG> composite_graphic_units; };`
  - `Res parse_res(const Ctx&, pugi::xml_node root, Diagnostics* diagnostics = nullptr);`

- [ ] **Step 1: Write the failing tests** (same `Fixture` helper, `ctx.path = "Res"`)

```cpp
TEST(schema_res_parses_font_draw_param_color_space_and_multimedia) {
  // One of each with every attribute; check BaseLoc, ids, FontFile/MediaFile text,
  // DrawParam Relative + LineWidth + a FillColor child, ColorSpace Type/BPC/Palette CV.
}

TEST(schema_res_parses_a_composite_graphic_unit) {
  // <CompositeGraphicUnits><CompositeGraphicUnit ID="9" Width="10" Height="4">
  //   <Content><TextObject ID="1" Font="1" Size="3" Boundary="0 0 10 4">
  //     <TextCode X="0" Y="2">A</TextCode></TextObject></Content>
  //   </CompositeGraphicUnit></CompositeGraphicUnits>
  // -> one unit, width 10, height 4, content.objects.size() == 1.
}

TEST(schema_res_skips_an_entry_without_an_id_with_a_warning) {
  // <Font FontName="A"/> -> no font, 1 Warning.
}

TEST(schema_res_rejects_wrong_root) { /* <ofd:Page/> throws SchemaError. */ }
```

- [ ] **Step 2: Run the tests to verify they fail.** Build — compile error.

- [ ] **Step 3: Implement `schema/res.hpp` / `res.cpp`.** Follow `Res.xsd`: the root is a repeated `choice` of the five collections, `BaseLoc` is required (missing: `Error`, value stays empty). `CT_DrawParam`'s pen fields stay optional (inheritance). A `Palette/CV` is a component list: `attr_array`-style read of the element text.

- [ ] **Step 4: Run the tests to verify they pass.** Build, then `./build/Debug/ofdview_tests.exe --filter schema_res`.

- [ ] **Step 5: Commit**

```bash
git add src/ofd/schema/res.hpp src/ofd/schema/res.cpp tests/test_schema_res.cpp CMakeLists.txt
git commit -m "feat: model the resource document"
```

---

### Task 5: Document and OFD schemas

**Files:**
- Create: `src/ofd/schema/document.hpp`, `src/ofd/schema/document.cpp`, `src/ofd/schema/ofd.hpp`, `src/ofd/schema/ofd.cpp`
- Test: `tests/test_schema_document.cpp`
- Modify: `CMakeLists.txt`

**Interfaces:**
- Consumes: Task 1, Task 3's `CT_Action`/`CT_PageArea`.
- Produces:
  - `document.hpp`: `CT_Permission`, `CT_VPreferences` (`page_mode`, `page_layout`, `tab_display`, `hide_toolbar`, `hide_menubar`, `hide_window_ui`, `zoom_mode`, `zoom`), `CT_OutlineElem`, `CT_Bookmark`; `struct PageRef { std::string id; std::string base_loc; };`, `struct TemplatePageRef { std::string id; std::optional<std::string> name; std::optional<TemplateOrder> z_order; std::string base_loc; };`, `struct CommonData { std::uint32_t max_unit_id{0}; CT_PageArea page_area; std::vector<std::string> public_res; std::vector<std::string> document_res; std::vector<TemplatePageRef> template_pages; std::optional<std::string> default_cs; };`, `struct Document { CommonData common_data; std::vector<PageRef> pages; std::vector<CT_OutlineElem> outlines; std::optional<CT_Permission> permissions; std::optional<CT_VPreferences> view_preferences; std::vector<CT_Bookmark> bookmarks; std::optional<std::string> annotations, custom_tags, attachments, extensions; };` `Document parse_document(const Ctx&, pugi::xml_node root, Diagnostics* = nullptr);`
  - `ofd.hpp`: `struct DocInfo { std::string doc_id; std::optional<std::string> title, author, subject, abstract_text, creation_date, mod_date, doc_usage, cover, creator, creator_version; std::vector<std::string> keywords; std::vector<std::pair<std::string,std::string>> custom_datas; };`, `struct DocBody { DocInfo doc_info; std::string doc_root; std::optional<std::string> signatures; std::vector<VersionRef> versions; };`, `struct VersionRef { std::string id; int index{0}; bool current{false}; std::string base_loc; };`, `struct OFD { std::optional<std::string> version; std::vector<DocBody> bodies; };` `OFD parse_ofd(const Ctx&, pugi::xml_node root, Diagnostics* = nullptr);`

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(schema_document_parses_page_area_as_x_y_w_h) {
  // PhysicalBox "10 10 210 297" -> {10,10,210,297}: width stays 210, not 200.
}

TEST(schema_document_parses_pages_templates_and_resources_in_order) {
  // Two PublicRes, one DocumentRes, TemplatePage ZOrder="Foreground", two Pages with
  // ID/BaseLoc -> every list in document order, template order Foreground, BaseLoc verbatim.
}

TEST(schema_document_reads_permissions_and_view_preferences) {
  // <Permissions><Edit>false</Edit><Print Printable="true" Copies="2"/></Permissions>
  // <VPreferences><PageMode>UseOutlines</PageMode><ZoomMode>FitWidth</ZoomMode></VPreferences>
}

TEST(schema_ofd_parses_docbody_docroot_and_signatures) {
  // Version="1.0"; DocInfo DocID/Title/CreationDate; DocRoot text;
  // <Signatures>/Doc_0/Signs/Signatures.xml</Signatures>; a Version entry ID/Index/Current/BaseLoc.
}

TEST(schema_document_rejects_wrong_root) { /* <ofd:Page/> throws SchemaError. */ }
```

- [ ] **Step 2-3: Run to fail; implement.** Follow `Document.xsd` and `OFD.xsd`: `ofd:DocRoot`, `PublicRes`, `DocumentRes`, `Signatures`, `Annotations`, `CustomTags`, `Attachments`, `Extensions` are element text (`ST_Loc`); `PageArea/PhysicalBox` is required by the schema (missing: `Error`, `{0,0,0,0}`). `MaxUnitID` is an `ST_ID`.

- [ ] **Step 4: Run the tests to verify they pass.** Build, then `--filter schema_document` and `--filter schema_ofd`.

- [ ] **Step 5: Commit**

```bash
git add src/ofd/schema/document.hpp src/ofd/schema/document.cpp src/ofd/schema/ofd.hpp src/ofd/schema/ofd.cpp tests/test_schema_document.cpp CMakeLists.txt
git commit -m "feat: model OFD.xml and Document.xml"
```

---

### Task 6: Signatures and Signature schemas

**Files:**
- Create: `src/ofd/schema/signature.hpp`, `src/ofd/schema/signature.cpp`
- Test: `tests/test_schema_signature.cpp`
- Modify: `CMakeLists.txt`

**Interfaces:**
- Produces:
  - `struct StampAnnot { std::optional<std::string> id; std::string page_ref; BBox boundary; std::optional<BBox> clip; };`
  - `struct SignedInfo { struct Provider { std::string provider_name; std::optional<std::string> version, company; }; Provider provider; std::optional<std::string> method, date_time; struct Reference { std::string file_ref; std::string check_value; }; std::vector<Reference> references; std::string check_method{"MD5"}; std::vector<StampAnnot> stamp_annots; std::optional<std::string> seal_base_loc; };`
  - `struct Signature { SignedInfo signed_info; std::string signed_value; };` `Signature parse_signature(const Ctx&, pugi::xml_node root, Diagnostics* = nullptr);`
  - `struct SignatureEntry { std::optional<std::string> id; std::string type{"Seal"}; std::string base_loc; };` `struct Signatures { std::optional<std::string> max_sign_id; std::vector<SignatureEntry> signatures; };` `Signatures parse_signatures(...)`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(schema_signature_parses_signed_info_stamps_and_seal) {
  // Provider@ProviderName, SignatureMethod, References/Reference@FileRef + CheckValue,
  // two StampAnnot (one with Clip), Seal/BaseLoc, SignedValue text.
}

TEST(schema_signatures_parses_entries_and_type) {
  // <Signatures><MaxSignId>10</MaxSignId><Signature ID="1" BaseLoc="Sign_0/Signature.xml"/>
  // <Signature ID="2" Type="Sign" BaseLoc="Sign_1/Signature.xml"/></Signatures>
  // -> types Seal and Sign, base_locs as written.
}

TEST(schema_signature_rejects_wrong_root) { /* SchemaError */ }
```

- [ ] **Step 2: Run to fail.** Build — compile error.

- [ ] **Step 3: Implement** to `Signature.xsd` / `Signatures.xsd`. `CheckValue` is base64 character data: read with `element_text` (trimmed); `SignedValue` is an `ST_Loc` read with `element_text`.

- [ ] **Step 4: Run to pass.** Build, then `--filter schema_signature` and `--filter schema_signatures`.

- [ ] **Step 5: Commit**

```bash
git add src/ofd/schema/signature.hpp src/ofd/schema/signature.cpp tests/test_schema_signature.cpp CMakeLists.txt
git commit -m "feat: model the signature and signature-list documents"
```

---

### Task 7: The remaining documents

**Files:**
- Create: `src/ofd/schema/extended.hpp`, `src/ofd/schema/extended.cpp`
- Test: `tests/test_schema_extended.cpp`
- Modify: `CMakeLists.txt`

**Interfaces:**
- Produces, one type set per remaining XSD, each with a `parse_*` entry point:
  - `AnnotationsFile { std::vector<AnnotationPageRef> pages; }`, `AnnotationPageRef { std::string page_id; std::string file_loc; };` (`Annotations.xsd`)
  - `PageAnnot { std::optional<std::string> id; std::string type; std::string creator; std::string last_mod_date; bool visible{true}; std::optional<std::string> subtype; bool print{true}; bool no_zoom{false}; bool no_rotate{false}; bool read_only{true}; std::optional<std::string> remark; std::vector<std::pair<std::string,std::string>> parameters; CT_PageBlock appearance; std::optional<BBox> appearance_boundary; }` and `Annotations { std::vector<PageAnnot> annots; }` (`Annotation.xsd`)
  - `CT_Attachment`, `Attachments` (`Attachments.xsd`)
  - `CT_CustomTag`, `CustomTags` (`CustomTags.xsd`)
  - `CT_Extension`, `Extensions` (`Extensions.xsd`)
  - `DocVersion`, `VersionFiles` (`Version.xsd`)

- [ ] **Step 1: Write the failing tests.** One `TEST` per document: `schema_annotations_parses_pages`, `schema_annotation_parses_an_appearance`, `schema_attachments_parses_entries`, `schema_custom_tags_parses_entries`, `schema_extensions_parses_properties_and_data`, `schema_version_parses_files`. Each parses a small document written from its XSD and checks ids, order, required attributes, and one diagnostic case (e.g. an attachment with no `Name`).

- [ ] **Step 2: Run to fail.** Build — compile error.

- [ ] **Step 3: Implement `extended.cpp`.** `Extension/Data` is `xs:anyType`: keep the element's text and nothing else, with a comment that a typed extension is out of scope.

- [ ] **Step 4: Run to pass.** Build, `--filter schema_`.

- [ ] **Step 5: Commit**

```bash
git add src/ofd/schema/extended.hpp src/ofd/schema/extended.cpp tests/test_schema_extended.cpp CMakeLists.txt
git commit -m "feat: model the annotation, attachment, tag, extension and version documents"
```

---

### Task 8: Resource resolution

**Files:**
- Modify: `src/ofd/resources.cpp`, `src/ofd/resources.hpp`
- Modify: `tests/test_resources.cpp` (additive only)

**Interfaces:**
- Produces: `ResourceSet parse_resources(pugi::xml_node res_root, std::string_view res_dir = {}, schema::Diagnostics* = nullptr);` (the existing one-argument overload stays); `ResourceSet load_resources(const Package&, schema::Diagnostics* = nullptr);`
- `ColorSpaceRes` gains `std::vector<std::vector<float>> palette;` so a colour can select an entry. Every other `ResourceSet` field stays.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(resources_reads_a_palette_from_the_colour_space) {
  // <ColorSpace ID="5" Type="RGB"><Palette><CV>0 0 0</CV><CV>255 0 0</CV></Palette></ColorSpace>
  // -> color_space("5")->palette.size() == 2, palette[1] == {255,0,0}.
}

TEST(resources_reads_a_font_charset_and_its_embedded_file) {
  // Charset="prc" Serif="true" FixedWidth="true" Bold="true" Italic="true" FontFile
  // -> the resolved package entry name.
}

TEST(resources_ignores_a_resource_document_that_is_not_well_formed) {
  // load_resources on a package whose PublicRes entry is junk: an empty set, diagnostics
  // recorded by the caller's sink stay empty (the failure is the Package layer's).
}
```

- [ ] **Step 2: Run to fail.** Build or run `--filter resources_`.

- [ ] **Step 3: Rewrite `resources.cpp` on `schema::parse_res`.** BaseLoc joining stays exactly as it is (`package_path(res_dir, base_loc)`), including the case-insensitive entry lookup `Package::read_entry` does. The PublicRes/DocumentRes merge and override order stay unchanged. `parse_resources` keeps working on a node without a package (`res_dir` empty).

- [ ] **Step 4: Run to pass.** `--filter resources_`, then full ctest.

- [ ] **Step 5: Commit**

```bash
git add src/ofd/resources.cpp src/ofd/resources.hpp tests/test_resources.cpp
git commit -m "feat: resolve the resource tree, palette included"
```

---

### Task 9: Page resolution -- the new `content.cpp`

**Files:**
- Modify: `src/ofd/content.cpp` (rewrite), `src/ofd/content.hpp`
- Modify: `src/ofd/paint.hpp`, `src/ofd/paint.cpp`
- Modify: `tests/test_content.cpp` (additive only; the existing 49 cases stay)

**Interfaces:**
- Consumes: `schema::Page`, `schema::CT_Color`, `schema::CT_AxialShd`/`CT_RadialShd`, `ResourceSet` (Task 8's palette), Task 1 diagnostics.
- Produces:
  - `PageContent parse_content(pugi::xml_node content_root, const ResourceSet& resources, schema::Diagnostics* diagnostics = nullptr);` (the existing two overloads stay, forwarding `nullptr`).
  - `PageContent page_from_schema(const schema::Page&, const ResourceSet&, schema::Diagnostics* = nullptr);` — the documented seam for a page tree without XML.
  - `Paint paint_from_color(const schema::CT_Color&, const ColorSpaceRes* color_space);` in `paint.hpp` — 表 26/27: `Value` (decimal or `#hex`) on the `[0, 2^BPC-1]` scale, else `Index` into the palette, else black; `Alpha` multiplies in; a gradient child keeps today's solid fallback.
  - `std::vector<GradientStop> gradient_stops(const schema::CT_AxialShd&);` and the radial twin — 8.3.4.2's distribution: the first absent position is 0, the last 1.0, the rest spread evenly between their neighbours.

- [ ] **Step 1: Write the failing tests** (append to `tests/test_content.cpp`)

```cpp
TEST(content_page_area_with_an_origin_keeps_its_own_size) {
  // <Page><Area><PhysicalBox>10 20 210 297</PhysicalBox></Area>...
  // -> width_mm 210, height_mm 297 (not 200/277).
}

TEST(content_composite_draws_the_resource_the_standard_names) {
  // A CompositeObject ResourceID="9" naming a CompositeGraphicUnit whose Content holds
  // one TextObject -> the composite's objects hold that text object.
}

TEST(content_paints_the_palette_colour_a_colour_space_declares) {
  // ColorSpace ID="5" Type="RGB" Palette CV="255 0 0" and <FillColor Index="0" ColorSpace="5"/>
  // on a Fill="true" path -> the fill is red (1,0,0), not black.
}

TEST(content_page_area_falls_back_to_its_template_then_the_document) {
  // No Area on the page, a Background template with PhysicalBox "0 0 120 80"
  // -> width 120, height 80; with neither, LayoutInput::page's size is kept.
}

TEST(content_distributes_gradient_stops_that_have_no_position) {
  // Two Segments with no Position -> positions {0, 1}; three -> {0, 0.5, 1};
  // <Segment Position="0.2"> in the middle of three keeps 0.2.
}

TEST(content_reads_an_image_border_as_the_standard_writes_it) {
  // <Border LineWidth="0.5"><BorderColor Value="255 0 0"/></Border>
  // -> ImageObject::border set with 0.5 mm and red, even though the layout does not draw it yet.
}

TEST(content_diagnostics_name_the_element_that_was_not_read) {
  // A TextObject with Size="abc" -> one Warning whose path contains "TextObject".
}
```

- [ ] **Step 2: Run them to verify they fail.** `./build/Debug/ofdview_tests.exe --filter content_` — the new cases fail or do not compile; the 49 existing ones still pass.

- [ ] **Step 3: Rewrite `content.cpp` as the resolver.**

Structure: `parse_content` → `schema::parse_page` → `page_from_schema`. Move the existing rules off the XML walk and onto the tree, in this order: draw parameter lookup (object's `DrawParam`, else the layer's, else none), pen resolution along `Relative` with the OFD defaults (`0.353` mm, Butt, Miter, `4.234`, dash 0), paint resolution (object → parameter chain → standard default; `Fill`/`Stroke` decide whether a paint is asked for at all), text fill/stroke colours and the transparent stroke default, `TextCode` running X/Y (表 46) and escape decoding (表 45), glyph maps attached to the code they precede, clips (object space, union per `Clip`, intersection across clips), image placement, composites (inline objects else the `CompositeGraphicUnit` named by `ResourceID`), layer `Type` slots, template references, page-area precedence (page → template → `LayoutInput::page`), `Alpha` into paints. It reads no XML.

Add `ImageObject::border` (`std::optional<Border>` with `line_width_mm`, `horizonal_corner_radius`, `vertical_corner_radius`, `dash_offset_mm`, `dash_pattern`, `Paint color`) to `content.hpp`; keep every other `PageContent` field as it is.

- [ ] **Step 4: Run the whole content set.** `./build/Debug/ofdview_tests.exe --filter content_` — 49 old + 7 new pass. Then the full suite: `ctest --test-dir build -C Debug --output-on-failure`.

- [ ] **Step 5: Commit**

```bash
git add src/ofd/content.cpp src/ofd/content.hpp src/ofd/paint.hpp src/ofd/paint.cpp tests/test_content.cpp
git commit -m "feat: resolve the page tree instead of reading XML in place"
```

---

### Task 10: Package resolution

**Files:**
- Modify: `src/ofd/package.cpp`, `src/ofd/package.hpp`
- Modify: `tests/test_package.cpp` (additive only)

**Interfaces:**
- Produces: `Package` keeps its API. `pages()`, the template entries, the resource entries and the signatures entry come from `schema::parse_ofd` + `schema::parse_document`, kept as members (`schema::OFD ofd_model_; schema::Document document_model_;`) so `document()` can still return the XML node.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(package_page_size_is_the_physical_box_width_and_height) {
  // Document.xml PageArea PhysicalBox="10 20 210 297" -> every page 210 x 297 mm.
}

TEST(package_rejects_a_physical_box_that_covers_no_area) {
  // "10 20 0 297" -> PackageError, message mentions PhysicalBox.
}

TEST(package_keeps_every_public_res_and_document_res_in_order) { /* two PublicRes, one DocumentRes */ }

TEST(package_reads_signatures_entry_from_ofd_xml) { /* OFD.xml DocBody/Signatures */ }
```

- [ ] **Step 2: Run to fail.** Build, run `--filter package_`.

- [ ] **Step 3: Implement.** `load()` parses OFD.xml into `schema::OFD` and Document.xml into `schema::Document`, keeping today's error wording for a missing `DocRoot`/`Document` root and for a page without `BaseLoc`. The page area becomes `width = physical_box.w, height = physical_box.h` and the fatal check `!(w > 0 && h > 0)`; the `x1 - x0` arithmetic and the ad hoc XML reads are deleted. `package_path(doc_dir, ...)` joining for pages, templates and resources is unchanged.

- [ ] **Step 4: Run to pass.** `--filter package_`, then full ctest (fixtures, demo smoke and view tests all open packages).

- [ ] **Step 5: Commit**

```bash
git add src/ofd/package.cpp src/ofd/package.hpp tests/test_package.cpp
git commit -m "feat: build the package from the parsed document tree"
```

---

### Task 11: Signature resolution

**Files:**
- Modify: `src/ofd/signature.cpp`, `src/ofd/signature.hpp`
- Modify: `tests/test_signature.cpp` (additive only)

**Interfaces:**
- Produces: `std::vector<SealStamp> read_seals(const Package& package);` unchanged; internally `schema::parse_signatures` + `schema::parse_signature`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(signature_stamp_page_ref_and_boundary_come_from_the_model) {
  // StampAnnot PageRef="7" Boundary="10 20 30 20" Clip="12 22 10 10"
  // -> the SealStamp keeps page_id "7" and boundary as written (Clip is still not applied:
  //    that known limitation is unchanged).
}

TEST(signature_seal_base_loc_is_resolved_against_the_signature_file) {
  // Signatures.xml in Doc_0/Signs/ naming Sign_0/Signature.xml whose Seal/BaseLoc names
  // "Seal.esl": the package entry read is Doc_0/Signs/Sign_0/Seal.esl.
}
```

- [ ] **Step 2: Run to fail.** Build, `--filter signature_`.

- [ ] **Step 3: Implement.** Replace the XML reads in `read_signature_file` / `read_seals` with the schema tree; the DER walking, embedded-package detection, picture sniffing and BaseLoc joining stay as they are.

- [ ] **Step 4: Run to pass.** `--filter signature_`, then full ctest.

- [ ] **Step 5: Commit**

```bash
git add src/ofd/signature.cpp src/ofd/signature.hpp tests/test_signature.cpp
git commit -m "feat: read seals from the parsed signature tree"
```

---

### Task 12: Report what the parser could not read

**Files:**
- Modify: `src/view/view.cpp`, `src/view/view_internal.hpp`
- Modify: `tests/test_view.cpp` (additive only)

**Interfaces:**
- Consumes: `parse_content(..., schema::Diagnostics*)`.
- Produces: `ViewCore::lay_out_page` fills one `schema::Diagnostics` per page. When it holds a `Warning`/`Error` (a `Legacy` alias is not a problem), `page_list` raises one `OFD_EVENT_ERROR` whose `message` is `"page <1-based>: <N> element(s) were not read as the standard writes them: <path>: <message>"` of the first one.

- [ ] **Step 1: Write the failing test**

```cpp
TEST(view_reports_a_page_it_read_with_defaults) {
  // A package whose page has <TextObject ... Size="abc">; the callback counts
  // OFD_EVENT_ERRORs; opening the page raises one whose message contains "page 1:"
  // and "Size".
}
```

- [ ] **Step 2: Run to fail.** Build, `--filter view_`.

- [ ] **Step 3: Implement.** The diagnostics live next to `laid_out` in `page_list`; a page raises one error for schema warnings, the existing degraded-font error stays separate (two different causes, two messages), and a `Legacy`-only page raises nothing.

- [ ] **Step 4: Run to pass.** `--filter view_`, then full ctest (both backends).

- [ ] **Step 5: Commit**

```bash
git add src/view/view.cpp src/view/view_internal.hpp tests/test_view.cpp
git commit -m "feat: report a page that was not read as the document wrote it"
```

---

### Task 13: Remove the dead reads, document the model

**Files:**
- Modify: `src/ofd/content.cpp`, `src/ofd/resources.cpp`, `src/ofd/package.cpp`, `src/ofd/signature.cpp`, `src/ofd/paint.cpp` (delete what the rewrites left unused)
- Modify: `README.md`
- Modify: `CMakeLists.txt` (if an earlier task missed a file)

- [ ] **Step 1: Delete dead code and confirm nothing else uses it**

Run: `grep -rn "parse_real_list\|boundary_of\|ctm_of\|attr_is_true\|paint_off\|decode_text_escapes\|read_cg_transform\|read_pen\|read_segments" src/ofd` — every helper the rewrites no longer call is removed; a helper `paint.cpp` or `path_data.cpp` still uses stays.

- [ ] **Step 2: Full build and test**

Run: `cmake --build build --config Debug --parallel` then `ctest --test-dir build -C Debug --output-on-failure` — expected `100% tests passed`, and `./build/Debug/ofdview_tests.exe` ends with `N tests, 0 failures`.

- [ ] **Step 3: Update `README.md`**

- `## Layout`: add `src/ofd/schema/` with one line per schema document, and a sentence saying it is "what the document says" while `resources.cpp`/`content.cpp`/`package.cpp`/`signature.cpp` resolve it into what the viewer draws.
- `## Known limitations`: remove the entries this change fixes — the `ColorSpace` paragraph (`Index`/palette/`BPC`), the `CompositeObject` paragraph's "draws nothing" for the resource form, and any page-area arithmetic claim. Add: patterns, Gouraud shading, annotations, actions and attachments are modelled but not drawn; a page the parser had to guess at is reported once through `OFD_EVENT_ERROR`.
- `## Conventions`: one line — schema types live in `namespace ofd::schema`, keep the XSD names, and must never include a render header.

- [ ] **Step 4: Commit**

```bash
git add -A src/ofd README.md CMakeLists.txt
git commit -m "docs: describe the schema layer, and drop the reads it replaced"
```
