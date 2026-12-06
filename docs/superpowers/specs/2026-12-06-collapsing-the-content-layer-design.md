# Collapsing the content layer into layout: design

## Intent

`layout.cpp` does not mention the schema. It consumes `ofd::PageContent`, a second object
model built by `content.cpp` with the same names and the same shape as `schema::Page` --
`TextObject`, `PathObject`, `ImageObject`, `CompositeObject`, `Layer` -- so reading the
file that draws a page tells you nothing about the standard it draws, and one schema
field costs three edits: the struct, the copy in `content.cpp`, the reader in
`layout.cpp`.

That fence was deliberate. `2026-12-05-ofd-schema-model-design.md` decided it, and gave
its reason: *"it moves 1000 lines of tested layout code and 49 content tests at the same
time as the parser is replaced, so a failure could be in either."* The parser
replacement has landed. The second half of that reason is gone, and what is left is the
first: the move itself.

So: layout consumes `schema::Page` directly, `content.{hpp,cpp}` is deleted, and the
rules it held -- defaults, draw-parameter inheritance, paints, escapes, deltas,
directions, area precedence -- become part of the layout pass, one method per object.

Goals:

- One object model. `schema::TextObject` is what text is, from the XML to the display
  list; no copy of it exists.
- `layout.cpp` reads as what it is: the part of the viewer that knows GB/T 33190-2016.
- One method per object type, each in its own file:
  `paint_text`, `paint_path`, `paint_image`, `paint_composite`, `paint_clip`.
- `DisplayList` unchanged, `src/render` untouched, public API unchanged.
- The same page lays out to the same display list: the existing layout tests, pixel
  tests and the 61 content tests (moved, see *Tests*) are the guard.
- Resolution knowledge stays internal to the layout pass: local types only
  (`DecodedCode`, `ResolvedPen`, `ResolvedClip`), never a second page model.

Non-goals:

- No renderer, display-list or backend change.
- No schema parse change. `src/ofd/schema/*` is read, not edited.
- No new rendering features: patterns, Gouraud shading, a picture's `Border`, actions
  and annotations stay unrendered, as today.
- Presence bits and editor round-tripping: still deferred.
- No change to what a page looks like, except the three differences listed under
  *Behaviour: preserved, and three deliberate differences*.

## Approaches

**A. Keep the fence; rename and document it.** `ofd::content::TextObject`, a field map
at the top of `content.hpp`, and the per-object methods in layout. Smallest change, no
test migration, but it answers "this looks unrelated" with a comment, and the third edit
per schema field stays. Rejected: the cost the user objected to is the duplicate model,
not its name.

**B. Collapse the fence** (picked). Layout reads `schema::Page`; `content.{hpp,cpp}`
disappears; the rules it held move into the layout pass, where they are written once and
read next to the code that uses them.

**C. Keep `PageContent` but have it hold schema pointers.** Deletes the copy without
deleting the seam: `PageContent` would be a list of references plus the resolved
additions. Rejected: two sources of truth per field (`page.is_visible` and
`object.visible`), and the optional-ness and compatibility spellings leak into layout
anyway -- C gets B's cost without B's single model.

## The how

### Files

```
src/ofd/layout.hpp              LayoutInput: const schema::Page*, template pages, resources
src/ofd/layout_internal.hpp     PagePainter, FontStore, ImageStore, DecodedCode,
                                ResolvedPen, ResolvedClip, helper declarations
src/ofd/layout.cpp              page size, slot order, layer walk, object dispatch, depth
src/ofd/layout_paint.cpp        pen/paint/gradient/clip resolution  (from content.cpp)
src/ofd/layout_text.cpp         paint_text: escapes, deltas, directions, glyph runs
src/ofd/layout_path.cpp         paint_path
src/ofd/layout_image.cpp        paint_image
src/ofd/layout_composite.cpp    paint_composite, container walk
```

`src/ofd/content.hpp` and `src/ofd/content.cpp` are deleted.

### `PagePainter`

The anonymous free functions of today's `layout.cpp` become one internal class, so the
parameters they thread (`list`, `fonts`, `images`, `frame`, `resources`, `inherited`) are
members. One public entry point, one private method per object:

```cpp
class PagePainter {
 public:
  PagePainter(const LayoutInput& in, DisplayList& list);
  // Paints one slot of one page: template first, then the page's own layers of that slot.
  void paint_page(const schema::Page& page, std::optional<PaintOrder> slot);

 private:
  void paint_layers(const schema::Page& page, std::optional<PaintOrder> slot);
  void paint_objects(const std::vector<schema::PageObject>&, const Frame&,
                     const DrawParamRes* inherited, int depth);
  void paint_object(const schema::PageObject&, const Frame&, const DrawParamRes*, int depth);
  void paint_text(const schema::TextObject&, const Frame&, const DrawParamRes*);
  void paint_path(const schema::PathObject&, const Frame&, const DrawParamRes*);
  void paint_image(const schema::ImageObject&, const Frame&, const DrawParamRes*);
  void paint_composite(const schema::CompositeObject&, const Frame&, const DrawParamRes*,
                       int depth);
  void paint_clip(const schema::CT_Clip&, const Frame&);

  FontStore fonts_;
  ImageStore images_;
  DisplayList& list_;
  const ResourceSet* resources_;
  // + fetch_entry for fonts and images
};
```

`layout_page()` keeps its signature and its promise: it never throws, and a font, an
image or an entry it cannot resolve degrades that item only.

### Where each rule of `content.cpp` lands

| today (`content.cpp`) | after |
|---|---|
| `decode_text_escapes` | `layout_text.cpp`: a `CT_TextCode` becomes a `DecodedCode` |
| `append_codes` (X/Y carry-over, `DeltaX` run-length expansion) | `layout_text.cpp`: `decoded_codes()` |
| `read_direction_of`, `char_direction_of` | `layout_text.cpp`: the same normalisation, private helpers |
| `PenStyle`, `inherited_pen`, `pen_of`, `draw_param_paint`, `object_draw_param` | `layout_paint.cpp`: `ResolvedPen` |
| `paint_of`, the `paint_from_color` calls | `layout_paint.cpp`; `paint.hpp` unchanged |
| `clip_text_of`, `clips_of` | `layout_paint.cpp`: `clip_area_item` builds one area, `paint_clip` unions the areas of one `Clip` into one item |
| `text_object_of` | `layout_text.cpp` (`paint_text` reads `schema::TextObject` directly) |
| `path_object_of` | `layout_path.cpp` |
| `image_object_of` | `layout_image.cpp` |
| `composite_object_of`, `append_objects` | `layout_composite.cpp` |
| `order_of(LayerType)`, `order_of(TemplateOrder)` | `layout.cpp` |
| `page_from_schema` (layers, area, template refs) | `layout.cpp`; `schema::Page` already carries the flattened `layers` and each `Layer::block_boundary` |
| `inherit_page_area` | `layout.cpp`: the area precedence is computed inside `layout_page()` |
| `parse_content` (both overloads), `ContentError` | deleted; callers use `schema::parse_page` |

`PageContent`'s resolved fields become local computations. The ones that carry a rule are
the ones that must survive verbatim:

- `fill_on`/`stroke_on`: `CT_Text::fill`/`stroke` when written, else fill-on/stroke-off
  (`value_or(true)` / `value_or(false)`). A draw parameter has colours, not switches.
- `fill`/`stroke` paints: the object's own colour, else the draw parameter's, else the
  default ink; `Alpha` multiplied in (255 when absent).
- pen fields (`line_width`, `cap`, `join`, `miter_limit`, `dash_offset`, `dash_pattern`):
  object, then the draw parameter chain along `Relative`, then the OFD default.
- painted text: `size` 3.5 when `CT_Text::size` is 0; `HScale` clamped to (0, 8], else
  1; `read_direction` normalised (0/90/180/270, and the generator spelling `1` for 90);
  `char_direction` likewise. `boundary` + `has_boundary` stay as the schema models them
  (`schema::TextObject::has_boundary` already exists).
- a clip area written as text is the exception: today it reaches the renderer with its
  raw `size`, `hscale` and directions (a text clip with no `Size` is a zero-size region),
  and it keeps doing so. The asymmetry is preserved deliberately and looks like a bug
  worth a separate fix, not a side effect of this one. Its glyph runs carry the area's own
  `Fill`/`Stroke`/`Alpha` as they always did, and no renderer reads them: the runs are a
  region, never ink.
- `Layer::clip` is `schema::Layer::block_boundary`; `Layer::type` is `paint_order_of`.

### `LayoutInput`

```cpp
struct TemplatePage {
  const schema::Page* content{nullptr};
  PaintOrder slot{PaintOrder::Background};
};

struct LayoutInput {
  const schema::Page* content{nullptr};
  // The page's template pages, in the document order the `Template` references appear.
  // The order is kept across slots: it decides both paint order within a slot and which
  // template supplies the page area when the page writes none.
  std::vector<TemplatePage> templates;
  const PageInfo* page{nullptr};      // Document.xml's PageArea: the last fallback
  const ResourceSet* res{nullptr};
  std::function<std::vector<std::byte>(std::string_view)> fetch_entry;
};
```

The page area follows 表 12 and today's `inherit_page_area`: the page's own `Area`, else
**the first template in document order** that writes one (per dimension -- a template
with a width and no height supplies the width only), else `PageInfo`. Slot order is for
painting, not for the area.

### Behaviour: preserved, and three deliberate differences

The clip rule is preserved, and it is not one of the differences: 8.4 makes the areas of one
`ofd:Clip` one region, so every area of a clip reaches the display list in the one `ClipItem` the
clip pushes, its contours filled by one winding rule -- the union, unless the areas agreed on
`Rule="Even-Odd"`. An item per `Clip/Area` would make the renderers intersect the nested clips
instead, and a clip whose two areas do not overlap would cut the object away entirely.

1. `ContentError` becomes `SchemaError`. `schema::parse_page` already rejects a wrong
   root with `SchemaError`, and `ofdview_api.cpp` gains that catch for the roots a load reads
   in one go (a bad `Resource.xml` still maps to `OFD_E_PARSE_FAILED`). A page's content is
   parsed lazily, when the page is laid out, and `relayout` lets a page it cannot read cost only
   the fallback size: a bad page therefore leaves `open` returning `OFD_OK` and reports
   `OFD_E_RENDER_FAILED` at the render. The three wrong-root tests move to
   `test_schema_page.cpp`.
2. `view.cpp`'s template loop no longer merges template pages into `PageContent
   templates[3]`. The `slot.width_mm`/`height_mm` lines it held were dead: `layout_page`
   never read a template's size. They go.
3. **Depth**: today two bounds exist -- `content.cpp` expands containers to 64, and
   `layout.cpp` stops painting composites at 32. The 64 is not fully redundant: inline
   composites are already bounded by the schema's own `kMaxContainerDepth`, but the
   objects a composite reaches through a `CompositeGraphicUnit` *resource* are parsed by
   the Res parser with its own bound, so the paint-time bound is what stops a unit that
   names itself. After, the one layout recursion keeps the 64 bound. Only inline
   composites nested deeper than 32 therefore paint more than they do today, never less;
   a broken document, but a visible difference, pinned by a test.

### Tests

- `tests/test_content.cpp` (61 tests) is split, test by test, and the plan records each
  one's destination:
  - **stays in `test_schema_page.cpp`**: wrong root (3), container nesting bound,
    unknown-object tolerance, and parse-shape assertions whose equivalents are not there;
  - **moves to `test_layout_text.cpp` / `test_layout_geometry.cpp`** as display-list
    assertions: escape decoding, `DeltaX` expansion, X/Y carry-over, read/char direction,
    `HScale`, hollow text and its pen, text colour and gradient, weight/italic, invisible
    objects, clips, boundary presence, image mask, hex colours, draw-parameter resolution;
  - **is deleted** only when another test already asserts the same thing.
- `tests/schema_objects.hpp` (new, test-only): `text_of`, `path_of`, `image_of`,
  `page_of`, `layer_of` build `schema::` structs. The 75 layout tests keep their present
  readability -- `text.size = 3.6f; text.read_direction = 90;` -- and set paints through
  a `color_of("255 0 0")` helper rather than hand-building `CT_Color`.
- `test_view.cpp`, `test_render_path.cpp`, `test_backend.cpp`, `test_color.cpp`: swap the
  includes and the constructions.

### Order of work

Two green commits:

1. **Structure, no behaviour change**: `PagePainter` + the file split, still reading
   `PageContent`. Tests unchanged.
2. **The collapse**: `LayoutInput` takes `schema::Page`, `layout_*` reads schema fields,
   `content.*` deleted, tests migrated.

While doing 2, the builder may keep a throwaway diff harness in the worktree -- lay out
the same XML through the old and the new path and compare the lists item by item -- but
it is not committed.

## What is left to the builder

- The per-test destination table for the 61 content tests. Every deletion names the test
  that covers it.
- The exact shape of `DecodedCode`, `ResolvedPen`, `ResolvedClip`.
- Whether `layout_composite.cpp` keeps its own file or joins `layout.cpp`; both are
  acceptable, the class is the same.
- Diagnostics stay where they are: `schema::parse_page` owns the sink, layout writes none.
