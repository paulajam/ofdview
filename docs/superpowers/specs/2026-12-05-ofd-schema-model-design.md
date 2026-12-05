# The OFD schema model: design

## Intent

The viewer has many wrong renders and they keep coming back. Almost every one of them
is a broken attribute read, not a broken rasteriser: the parser turns XML straight into
a render-shaped `PageContent`, and every rule -- schema defaults, draw-parameter
inheritance, aliases real generators write, clip coordinates, page-area precedence --
is re-invented inside `content.cpp`. There is no layer that can say "this is what the
document wrote", so a bad read is a wrong pixel and the next fix breaks another rule.

This change puts the standard between the XML and the renderer. The object model is
`docs/OFD-Schema/*.xsd` (and the tables of GB/T 33190-2016, `OFD 标准规范.pdf`); the
document tree is a faithful, typed parse of it; a separate resolver -- the one place
that knows rendering semantics -- turns that tree into the layout input.

Goals:

- One struct per XSD complex type and element, named after it, so a table and a field
  can be read side by side.
- Every attribute the standard defines is read, defaulted where the schema defaults it,
  and left `std::optional` where "absent" has a meaning of its own.
- A diagnostics channel: an unreadable value, an absent required attribute, an unknown
  element and a compatibility alias are reported with the element path instead of
  silently becoming a default.
- Rendering semantics live in the resolver only, and are covered by tests.
- No public API change; the renderers and the display list are untouched.

Non-goals:

- Rewriting `layout.cpp`, the display list or the backends.
- Rendering features that do not exist yet (patterns, Gouraud shading, annotations,
  video, actions, selection). The model carries them; the resolver may still ignore
  them, as it does today.
- Signature verification.
- A schema validator (XSD assembly, regex over `xs:string` patterns). The model is
  typed C++ and the parse layer validates what the type means, not what the XSD
  grammar would accept.

## Where the current layer goes wrong

All of these were found reading the standard against `src/ofd`:

1. `ST_Box` is `x y w h` (表 2), but `package.cpp` and `content.cpp` read
   `PhysicalBox` as `x0 y0 x1 y1` and compute `width = values[2] - values[0]`. A page
   area of `10 10 210 297` becomes 200 x 287 mm.
2. 表 12 gives the page-area precedence: the page's own `Area`, else the template
   page's, else `CommonData/PageArea`. `content.cpp` never looks at the template's.
3. 表 49/50: a `CompositeObject` carries its content in a `CompositeGraphicUnit`
   resource the `ResourceID` names; `content.cpp` reads inline children only, so a
   document written to the standard draws nothing.
4. 表 26/27: a `CT_Color` may select a palette entry by `Index` inside the
   `ColorSpace` the document declares, and each channel is an integer in
   `[0, 2^BPC-1]`. `paint.cpp` decodes components by count and ignores `ColorSpace`
   entirely.
5. 表 34 says a unit's `Clips` are in object space; the current code applies the area's
   `CTM` but not uniformly, and the same value is interpreted differently for clips than
   for objects.
6. `Alpha` defaults to 255 in `Page.xsd` and to 0 in 表 34 (`0 表示全透明`, which would
   make every object invisible). The XSD wins; the conflict is recorded where the
   default is applied.
7. Aliases real generators write (`DrawParamID`, `Color`, `Data` on a path,
   `Rule="EvenOdd"`, a `Boundary` on a `PageBlock`, a `Path` clip area) are mixed into
   the same reader functions as the schema's own spellings, so a compatibility rule is
   indistinguishable from a standard one.

## Architecture

Four layers, each with one job. Only the last two know what a page looks like.

```
ZIP + XML (zip.cpp, xml.cpp, pugixml)
        |
        v
schema model + parse        src/ofd/schema/*        "what the document says"
   OFD, Document, Res, Page, Signatures, Signature,
   Annotation, Attachments, CustomTags, Extensions, Version
        |
        v
resolution                  content.cpp, resources.cpp, package.cpp, signature.cpp
   resources -> ResourceSet, page tree -> PageContent "what the viewer draws"
        |
        v
layout                      layout.cpp -> DisplayList      (unchanged)
        |
        v
render                      render/*                        (unchanged)
```

### The schema model

- One header per schema document, mirroring its element and complex-type names:
  `schema/ofd.hpp` (`OFD`, `OFD::DocBody`, `CT_DocInfo`), `schema/document.hpp`
  (`Document`, `CT_PageArea`, `CT_Permission`, `CT_VPreferences`, `CT_OutlineElem`,
  `CT_Bookmark`), `schema/page.hpp` (`Page`, `CT_GraphicUnit`, `CT_Text`, `CT_Path`,
  `CT_Image`, `CT_Composite`, `CT_Layer`, `CT_PageBlock`, `CT_Clip`, `CT_Color`,
  `CT_Pattern`, `CT_AxialShd`, `CT_RadialShd`, `CT_GouraudShd`, `CT_LaGouraudShd`,
  `CT_CGTransform`, `CT_Dest`, `CT_Action`, `CT_Region`), `schema/res.hpp`
  (`Res`, `CT_ColorSpace`, `CT_DrawParam`, `CT_Font`, `CT_MultiMedia`, `CT_VectorG`),
  `schema/signature.hpp` (`Signatures`, `Signature`, `StampAnnot`, `Seal`), and
  `schema/extended.hpp` (`Annotations`, `PageAnnot`, `Attachments`, `CustomTags`,
  `Extensions`, `DocVersion`).
- Types keep the XSD spelling (`CT_Text`, not `Text`). A field keeps the attribute
  spelling, lower-cased first letter (`boundary`, `line_width`, `read_direction`).
  Enumerations become scoped enums with the XSD member names (`CapStyle::Butt`,
  `LayerType::Background`, `ReflectMethod::RowAndColumn`).
- An element that extends a complex type is a struct deriving from it, mirroring the
  XSD: `TextObject : CT_Text` adds `id`, `PathObject : CT_Path` adds `id`.
- Geometry is `float` (`BBox`, `Matrix`, and a new `Pos`), shared with `types.hpp`. The
  schema says `xs:double`; a page is measured in millimetres and float carries ~7
  digits, far past any output resolution. Documented once in `schema/read.hpp`.
- A field is `std::optional<T>` when absence is meaningful:
  - the value takes part in inheritance (`CT_GraphicUnit::line_width` vs
    `CT_DrawParam::line_width` vs the OFD default);
  - the value is optional in the schema and its absence is a different instruction
    than any value (a `Boundary` not written vs a box of zero size; `Fill` vs its
    default).
  A field is a plain `T` with its `Page.xsd` default when the schema gives
  `default="..."` and the value is not inherited (`alpha`, `visible`, `size`,
  `read_direction`, `stroke`, `fill`, `hscale`).
- `ST_Array` is read as `std::vector<float>`; `ST_Box` as `BBox` (`x y w h`); `ST_Pos`
  as `Pos`; `ST_Loc` and `ST_ID`/`ST_RefID` stay `std::string` -- they are joined to a
  directory or looked up in a table later, and keeping their spelling shows what the
  document wrote.
- Compatibility aliases are read by the schema parser, next to the standard field they
  stand in for, and each one records a `Diagnostics` entry of `Severity::Legacy`:
  `DrawParamID` for `DrawParam`, `Color` for `FillColor`, `Data` for
  `AbbreviatedData`, `EvenOdd` for `Even-Odd`, `Path` for `PathObject` in a clip area,
  `Boundary` on a `PageBlock`, `ZOrder="Body"` on a `Page/Template`, `DeviceColor`?
  No -- only the set `content.cpp` already honours today, plus the two the standard
  requires and the current parser misses (Res composite content, palette colours).
- `schema::Page` names the root's element type; each schema document gets one parse
  entry point: `parse_page`, `parse_document`, `parse_ofd`, `parse_res`,
  `parse_signatures`, `parse_signature`, `parse_annotations`, `parse_annotations_file`,
  `parse_attachments`, `parse_custom_tags`, `parse_extensions`, `parse_version`. Each
  takes the root node (the element, not the `pugi::xml_document`), a
  `schema::Diagnostics*` and returns the model; a root of the wrong name throws
  `SchemaError`.

### Reading (schema/read.hpp)

One `Ctx` carries what every reader needs:

```cpp
struct Ctx {
  std::string_view ns;             // xml::kOfdNs: accepts every OFD namespace
  Diagnostics* diagnostics{nullptr};
  std::string path;                // "Page/Content/Layer/TextObject"
};
```

Readers: `attr_string`, `attr_real`, `attr_int`, `attr_bool`, `attr_box`,
`attr_matrix`, `attr_array`, `require_string`, `require_real`, `require_int`,
`require_ref`, `element_text`, `element_text_exact`, `child`, `children`,
`child_ctx`. Each records one diagnostic and returns `std::nullopt` for a value it
cannot read; defaults are applied by the caller with `value_or`. A diagnostic names the
path and the attribute (`Page/Content/Layer/TextObject[1]@LineWidth: "abc" is not a
number`).

`Diagnostics` is a vector with a size cap (the first 64 entries are kept and a final
"and N more" entry), so a hostile document cannot make the viewer allocate per
diagnostic.

### Resolution (existing files, rewritten)

- `resources.cpp`: `ResourceSet` is built from `schema::Res`. BaseLoc joining and the
  PublicRes/DocumentRes merge stay here. `parse_resources(pugi::xml_node)` remains, now
  as parse + resolve.
- `content.cpp`: `PageContent` is built from `schema::Page`. This file owns every
  rendering rule the standard states: draw-parameter inheritance along `Relative`, the
  object-over-parameter override, the OFD defaults, text fill/stroke colours, path
  fill/stroke, clips (object space, union per `Clip`, intersection across `Clip`s), the
  image placement pair, layer `Type` slots, template references, the page area
  precedence (page -> template -> CommonData), `Alpha` into paints, and the compat
  aliases' effect. It does not read XML.
- `package.cpp`: `PageInfo`, template entries and resource entries come from
  `schema::OFD` and `schema::Document`. `Package::document()` keeps returning the
  `pugi::xml_node` for compatibility, so the XML document stays owned where it is.
- `signature.cpp`: `SealStamp` and the seal bytes come from `schema::Signatures` and
  `schema::Signature`.
- Every one of these keeps its current public signature; the new `Diagnostics` overloads
  are additive.

## Decisions and why

**Keep `PageContent` as the layout input; do not feed the schema tree to `layout.cpp`.**
The alternative -- delete `PageContent` and resolve references inside layout -- makes one
model instead of two, but it moves 1000 lines of tested layout code and 49 content tests
at the same time as the parser is replaced, so a failure could be in either. Keep the
fence: schema tree = the document, `PageContent` = the drawing, resolver = the only place
the two meet. Cost: the resolver copies values; it is a per-page cost paid once.

**No code generation from the XSD.** A generator would add a build-time tool dependency
(Python, or a new CMake step) in a project that vendors everything it needs and builds
with MSVC alone. The schema is 1325 lines and ~45 types; hand-written structs with the
XSD name in a comment are reviewable against the file, and the compatibility rules are
hand-written anyway. Cost: a schema edit is a manual edit. Acceptable for a frozen
national standard.

**Diagnostics rather than strictness.** A document that breaks a schema rule must still
render as much as it can -- that is what a viewer is for -- but every degradation is
recorded and reportable. `parse_*` never throws for a value it cannot read.

**Keep every alias the current parser honours.** They are what documents in the wild
write; they move into the schema layer with a `Legacy` diagnostic so they are visible in
tests and in the field.

## What is left to the builder

- The exact field lists: follow the XSDs in `docs/OFD-Schema` and the plan's per-task
  tables; they are the complete list for each type.
- The tests each task names; a type without a test is a type nobody checked against the
  XSD.
- The order of the compatibility aliases' diagnostics and the wording of messages.
- Whether `ST_Array` accepts `,` as a separator (the current parser accepts it for
  `Glyphs`); keep accepting it, with a `Legacy` diagnostic.
