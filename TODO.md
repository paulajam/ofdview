# Follow-ups

Known, deliberate debt. Each entry names the code, what is wrong, and the smallest fix. The
"Known limitations" section of `README.md` is a different list: those are behaviours this viewer
does not implement, chosen on purpose. These are loose ends in code that is otherwise finished.

## The schema-model review (2026-12-05) -- paid

All thirteen findings from the independent review of the schema layer are fixed. The rulings worth
keeping are now stated where the code applies them, not here:

- A page report names the first `Warning` or `Error` entry, never a `Legacy` alias.
  (`src/view/view.cpp`, pinned by `tests/test_view_input.cpp`.)
- Attributes the schema marks `use="required"` are read with the `require_*` readers, so an absent
  one is an `Error` with the attribute's path. (`src/ofd/schema/read.cpp`, `page.cpp`,
  `document.cpp`, `signature.cpp`; pinned by `tests/test_schema_*.cpp`.)
- A gradient with no `Extend` pads (`extend == 1`), as the reference reader does, although
  `Page.xsd` defaults it to 0. Pinned by `tests/test_color.cpp` so a change here is a failing test.
- A `Boundary` the document wrote but this layer could not read keeps `has_boundary` set and an
  empty box, so the layout pass drops the unit rather than drawing it at the origin. The presence
  bit is stated in `src/ofd/schema/page.hpp` (the `has_boundary` comment) and the drop in
  `src/ofd/layout_composite.cpp` (`object_has_boundary` and the zero-box early return in
  `paint_object`); pinned by `tests/test_layout_resolution.cpp`'s
  `resolution_tells_a_written_boundary_from_a_missing_one` and
  `resolution_keeps_a_written_boundary_it_could_not_read`.
- A colour's channel model comes from its component count; the colour space's declared `Type` is
  modelled and tested but does not overrule it. Stated in `README.md`.
- `PageBlock@Thumbnail` belongs to `CellContent` (`CT_CellContent`), not to `Pattern`.
- `PageBlock::boundary` is a compatibility parse only: a block inside a layer's object list merely
  groups, and a block that wraps layers hands its Boundary to each layer's `block_boundary`.

`src/ofd/schema/document.cpp` now reads `TemplatePage@ZOrder` the way `page.cpp` reads a page's
`Template@ZOrder`: `Body` and an unknown slot are `Legacy` diagnostics, and an unknown slot is read
as `Background`.
