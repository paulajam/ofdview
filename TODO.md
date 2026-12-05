# Follow-ups

Known, deliberate debt. Each entry names the code, what is wrong, and the smallest fix. The
"Known limitations" section of `README.md` is a different list: those are behaviours this viewer
does not implement, chosen on purpose. These are loose ends in code that is otherwise finished.

## From the schema-model review (2026-12-05)

Thirteen minor findings from the independent review of the schema layer
(`docs/superpowers/specs/2026-12-05-ofd-schema-model-design.md`), deferred when the branch merged.
None changes a page that renders correctly today; they are correctness on paper, dead code, and
diagnostics quality. All of them are inside code that the review verified otherwise.

1. **The per-page report can name a `Legacy` entry it did not count.** `src/view/view.cpp`
   (`lay_out_page`, the unread-diagnostics block) counts `Warning` + `Error` but prints
   `diagnostics.entries().front()`. If the first entry is a compatibility alias and a `Warning`
   follows, the message points at the one thing that is acceptable. Fix: print the first entry whose
   severity is `Warning` or `Error`; keep the count as is. Test: extend
   `view_reports_a_page_it_read_with_defaults` with an input that writes a Legacy alias first.

2. **Stale comment on `CompositeObject`.** `src/ofd/content.hpp` (the comment above
   `struct CompositeObject`) still says a composite that only names a `ResourceID` draws nothing;
   `content.cpp` resolves it. Fix: say both forms are read, as the code comment in
   `composite_object_of` already does.

3. **`Pattern@Thumbnail` is read from the wrong element.** `src/ofd/schema/page.cpp`
   (`read_pattern`) reads `Thumbnail` from `ofd:Pattern`; `Page.xsd` puts that attribute on
   `CellContent` (`CT_PageBlock` extension). Nothing consumes it. Fix: read it from `CellContent`
   and move the field in `page.hpp` (or document it as a Legacy spelling).

4. **Two small things in `page.hpp`.** `struct Layer`'s comment says a block that writes a
   "Balance" (a typo for `Boundary`); and `PageBlock::boundary` is parsed, warned about as Legacy,
   and never read by the resolver (`content.cpp` only takes `(*block)->objects`). Fix: correct the
   word, and either honour the field or say in the header that only `collect_layers` carries a
   block's clip onto its layers.

5. **`page_from_schema` discards its `diagnostics` parameter.** `src/ofd/content.cpp` starts with
   `(void)diagnostics;`. The parameter was added as a stable seam, so a caller passing a sink gets
   nothing. Fix: say so in `content.hpp` (only `schema::parse_page` writes to it) or drop the
   parameter from both.

6. **Dead code left from the rewrite.**
   - `src/ofd/numbers.hpp`: `parse_real_list` has no caller any more.
   - `src/ofd/package.cpp`: the comment above `res_entries` still describes the removed
     "whitespace-separated list of numbers" parser; `<charconv>`, `<cctype>`, `<cmath>`,
     `<system_error>` have no remaining use.
   - `src/ofd/schema/page.cpp`: `fill_rule_of` is never called (`read_path_object` parses `Rule`
     inline).

7. **`read_page_area` is duplicated.** `src/ofd/schema/page.cpp` and
   `src/ofd/schema/document.cpp` hold near-identical copies of the same `CT_PageArea` parser (the
   type is shared through `document.hpp`). Fix: keep the `page.cpp` one and have `document.cpp`
   call it.

8. **`read_signed_info` returns an `optional` that is never empty.** `src/ofd/schema/signature.cpp`:
   no path returns `std::nullopt`, so the `if` in `parse_signature` is always true. Fix: return
   `SignedInfo` by value, or make the empty case real.

9. **Some `use="required"` attributes are read with `attr_*`, so they are silent when absent.**
   `src/ofd/schema/page.cpp`: `CT_RadialShd@EndRadius`, `CT_LaGouraudShd@VerticesPerRow`,
   `CT_GouraudShd/Point@X` and `@Y`; `src/ofd/schema/signature.cpp`: `StampAnnot@Boundary`;
   `src/ofd/schema/document.cpp`: `Page@ID` (while `@BaseLoc` two lines below uses
   `require_string`). Related: `document.cpp` gives `TemplatePage@ZOrder="Body"` no `Legacy`
   diagnostic and ignores an unknown value, where `page.cpp` records both for `Template`.

10. **A gradient with no `Extend` resolves to 1 (pad), and no test pins it.** `src/ofd/paint.cpp`
    (`paint_from_color`) uses `extend.value_or(1)` while `Page.xsd` says 0. The ruling is recorded
    in the design doc and the README; add a test so a future edit to the default is a failing test
    rather than a silent pixel change.

11. **README overstates the colour model.** The colour bullet says the `ColorSpace` reference
    selects the channel model; `paint.cpp` still decides Gray/RGB/CMYK from the component count
    only, and `ColorSpaceRes::type` is read by nobody. Fix: use the type (or report a mismatch), or
    soften the sentence.

12. **A written-but-unreadable `Boundary` now draws nothing.** `src/ofd/schema/page.cpp` sets
    `has_boundary` from attribute presence while the box itself stays `{0,0,0,0}`, so
    `layout.cpp`'s early return drops the unit; the removed reader dropped the flag instead and
    drew at the origin. The diagnostic is raised, so this is defensible. Fix: decide which is
    wanted and write it in `content.hpp`'s `has_boundary` comment, with a test either way.

13. **`ClipText::has_boundary` is always true.** `src/ofd/content.cpp` (`clip_text_of`) no longer
    copies the text area's own flag, and nothing reads it (`layout.cpp` assigns and ignores). Fix:
    drop the field or carry the real value.

## How to work these

- Build and test as in `README.md`: `cmake --build build --config Debug --parallel`,
  `ctest --test-dir build -C Debug --output-on-failure`.
- Each fix is one test first: the tiny cases in `tests/test_content.cpp`, `tests/test_schema_*.cpp`
  and `tests/test_view_input.cpp` are where these behaviours are pinned.
- Findings 1, 9 and 10 change what a host or a document sees; treat them as fixes with tests.
  The rest are comment, dead-code and duplication clean-ups that the suite already covers.
