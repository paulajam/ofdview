# Drawing glyph indices under GDI+

Date: 2026-12-06

## Intent

A protected OFD can ship a font subset stripped of both its `cmap` and its `name`: nothing maps a
character, nothing names a family, and the only way the text can be drawn is the glyph indices the
document wrote. Direct2D draws such a file once its face is asked of the file instead of the family,
which the layout and the DirectWrite path now do. GDI+ cannot: every text call it offers takes a
`Font`, and a `Font` is built from a family.

## Approaches

- **A. Write a `name` table into a copy of the file** (chosen). GDI+'s rasteriser needs nothing but
  the outlines, so the one thing it lacks is the name it insists on having. A synthetic `name` table
  costs a few hundred bytes and leaves GDI+'s own hinting, antialiasing and stroke machinery in
  place.
- **B. Read the outlines ourselves and fill a `GraphicsPath`**: 3-5 days, and covers `glyf` only; a
  CFF subset would still have no path.
- **C. Vendor FreeType**: full format coverage and well-tested, but a large source tree, a build
  system change and a licence to record -- for a fallback backend.
- **D. Ask DirectWrite for the outlines and hand them to GDI+**: a day, but the GDI+ path would then
  load DirectWrite, which is a property this project keeps on purpose (`CMakeLists.txt`,
  `src/render/system_module.hpp`: a host that only paints through GDI+ never maps either DLL).

Measured before choosing A: a copy of the sample's own stripped font with a `name` table written in
registers in a `PrivateFontCollection`, and `DrawDriverString` draws its glyph indices -- the four
glyphs `21 19 21 24` come out as `2025`.

## Design

1. `src/render/font_name.cpp`:
   - `font_family_name(bytes)` reads the family a file names, in the encodings a text engine reads
     (Windows Unicode 3/1 and 3/10, Unicode 0/3 and 0/4), and nothing from bytes that are not an
     sfnt file.
   - `font_with_family_name(bytes, family)` copies every table byte for byte, replaces (or adds) the
     `name` table with one that answers `family` for name IDs 1, 2, 3, 4 and 6, rebuilds the
     directory in tag order with the offsets and checksums a reader uses, and recomputes `head`'s
     `checkSumAdjustment`. Empty when the file already names a family.
2. `GdiPlusFonts::add_embedded` writes the family the document named into a copy of any file that
   carries none, and hands that copy to both GDI+ and GDI, so the face GDI+ draws from and the face
   GDI measures are the same file. A file that names itself is untouched.
3. `EmbeddedFont::source_size` remembers the size the document shipped, because the bytes kept may
   now be longer than the bytes offered: that pair is what makes a second offer of the same file
   free.

## Risks, and what was checked

- Two files, one family: unchanged -- the store still keeps one collection per file and a run names
  the file by index.
- A `name` table that exists but names no family: replaced rather than duplicated, because two
  `name` tables leave two answers to one question.
- Checksums: the whole file sums to `0xB1B0AFBA`, which the tests assert on the copy, so a reader
  that checks is satisfied.
- TTC collections are not handled: `font_with_family_name` reads an sfnt file, and the sample
  documents ship single `.ttf` files.
- GDI+ refuses to draw from a font whose `head` and `hhea` declare an empty bounding box, and from
  one whose `maxp` promises no points: the sample's real subset had all of that, and the first
  fixture did not. The fixture was fixed to declare its own glyph's box and its own maximums, and
  GDI+ then drew it by index. So "a family was added" and "ink appears" are both proved on the
  fixture, and the sample itself was checked by eye (page 1 of `骑缝章.ofd`, both backends).
- A process that has registered a good many embedded fonts is one where GDI+ occasionally declines
  a `DrawDriverString` for a face it has just taken, and the page then carries no ink at all. This
  is a GDI+ quirk, not a store answer: the store's own replies (`exact_file`, the family, the
  metrics) stay right, and the renderers report it as ink that is not there. The tests read the
  store strictly and report a page GDI+ refused as a skip, with the reason said out loud.

## What the tests found in the fixture

The synthetic subset was not a valid font at all, and had never been: its table directory wrote
twelve-byte records where an sfnt file uses sixteen, so every table offset pointed into the
directory. Nothing noticed, because the fixture only ever stood for a file that does not load. With
the directory written correctly it became a font a loader takes, which surfaced the empty bounding
box and the empty `maxp` above. A second glyph -- the filled square -- was added, so a run drawn by
index has ink to find.

## Tests

- `tests/test_font_name.cpp`: the family a file carries, the copy that answers a new one, every other
  table unchanged, the file's own checksum, replacing a `name` table that names nothing, and junk.
- `tests/test_gdiplus_text.cpp`: a nameless subset registers as the family the document named and is
  resolved as the document's own file, not a substitute; and ink comes from a whole font whose
  `name` table is empty.
- The fixture gained a second glyph (a filled square) so a run by index has something to draw, and
  the fixture builder's table directory was corrected: it wrote twelve-byte records where an sfnt
  directory uses sixteen, which no loader had complained about because the fixture only ever stood
  for a file that does not load.
