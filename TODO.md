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

## A masked layer per rectangular clip (2026-12-07) -- open

`push_clip` in `src/render/d2d_renderer.cpp` implements every clip as a layer masked by the item's
geometry: a mask the size of the page and a composite, per clip. A `Boundary` is always a rectangle
(`clip_item` builds four corners and a `Close`), so Direct2D's `PushAxisAlignedClip` -- no mask, no
intermediate surface -- would make the same cut for the overwhelming majority of clips.

The layout no longer pushes a clip that covers the page (`covers_page` in
`src/ofd/layout_composite.cpp`, pinned by `tests/test_layout_geometry.cpp`), which is what made
`convert.ofd` -- 4283 glyphs on its first page, each carrying the page box as its `Boundary` -- cost
4284 layers in every frame, 1.9 GB of commit in the 32-bit build, and the driver crash that started
this. A document whose glyph boxes are *smaller* than the page still pays one layer per glyph, and
still runs into that wall.

The smallest fix: in `push_clip`, when the region is a rectangle that stays axis-aligned under the
target's transform, push it with `PushAxisAlignedClip` -- the rectangle in the clip's own space, not
scaled into pixels, because a render target applies its transform to the clip as it does to the
drawing under it -- and pop it with `PopAxisAlignedClip`; the pop stack records which of the two was
pushed. Anything else (a `Clip` of arbitrary path segments or glyph outlines, a group that turns or
shears its children) keeps the masked layer.

What holds it back is a test, not the code: it is implemented and measured, and it does fix the
memory, but it breaks `doc_render_matches_the_control_export` (`tests/test_doc_api.cpp`). The
control's export and the document API draw one page at scales that differ in the fourth decimal
(`1.0000` against `1.0001`, because the API fits the page into the bitmap the control exported), and
the masked layer's continuous antialiasing hides that difference; a pixel-snapped rectangle exposes
it -- 377 pixels apart by up to 12. So the work is either that test learning a tolerance, or the two
paths agreeing on one scale first.


## Windows XP needs an image path that does not want WIC (2026-12-07) -- open

The binaries are linked for Windows XP now: subsystem 5.01 on x86 and 5.02 on x64, and YY-Thunks
(NuGet, `Directory.Build.props`) stands in for the entry points a Windows 10 SDK build imports that
XP never had. Loading `ofdview.dll` there is no longer the blocker; the pictures are.

`src/render/gdiplus/gdiplus_images.cpp` and `include/ofdview/ofdview.hpp`'s PNG writer decode and
encode through WIC (`IWICImagingFactory`, `windowscodecs.dll`), which is Windows Vista and newer. On
XP `CoCreateInstance(CLSID_WICImagingFactory)` answers nothing, so a page with a picture draws
without it and an export to PNG fails.

The smallest fix is two paths, and neither needs new code in a format:

- Decoding: `src/render/gdiplus/gdiplus_images.cpp` already decodes with `GdipLoadImageFromStream`
  over a memory stream -- GDI+ 1.0 carries its own PNG, JPEG, BMP, GIF and TIFF codecs and Windows
  XP ships it -- so the GDI+ backend needs no WIC at all. Only `src/render/image_cache.cpp`, the
  Direct2D backend's, does. A picture on XP therefore wants the GDI+ backend, which is what
  OFD_BACKEND_AUTO already falls back to when Direct2D cannot be made.
- Encoding: `include/ofdview/ofdview.hpp`'s `render_to_png` opens `CLSID_WICImagingFactory` itself
  and never asks which backend drew, so it fails on XP even behind GDI+. GDI+ can write PNG on its
  own -- `GdipSaveImageToStream` with the `image/png` codec from `GetImageEncoders`, present since
  GDI+ 1.0 -- so the writer only has to pick the codec, and carry the DPI the export documents by
  setting the `pHYs` chunk on the image before saving it.

Neither is started: none of this has been run on a machine with XP, and the DPI and font paths
have not been exercised there either.
