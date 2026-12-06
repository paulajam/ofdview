# Clipping to the page and to the unit's Boundary

Date: 2026-12-06

## Intent

Ink a document draws outside its page, and ink a unit draws outside its own `Boundary`, must not
show. Both are read as hard cuts: the page is the page's area, and a unit is the area its box says
it is.

## Approaches

- **A. Both cuts in the layout pass** (chosen). The page box and every unit's box reach the display
  list as `ClipItem` pairs. One mechanism for both rules, visible to every consumer of the list,
  and testable without a render surface.
- **B. Only the page** (rejected). Leaves a unit's ink free to cross its own box, which is the half
  of the request that a reader notices first.
- **C. Cut the box, grown by half the pen width** (rejected). Saves a stroke drawn along its own
  bounding rectangle from losing its outer half, but the guarantee becomes "no more than half a pen
  width outside", which is not what was asked for, and the pen width would have to be known where
  the clip is built.

Within A, the page cut could have gone to the renderers instead of the item stream: they know
`width_dip`/`height_dip` already. It did not, because a window or bitmap surface leaves no way to
read back what landed outside the page box, so a renderer-side cut would be the one piece of this
change no test could see.

## Design

1. `layout_page` (`src/ofd/layout.cpp`): when the page box is known (`width_mm > 0 && height_mm >
   0`), push `clip_item(BBox{0, 0, width_mm, height_mm}, Frame{})` before the first slot and pop it
   after the last, so every template and layer of the page is inside it. A page whose box is not
   known pushes nothing: a malformed document must not become a blank page.
2. `PagePainter::paint_object` (`src/ofd/layout_composite.cpp`): a unit that wrote a `Boundary` gets
   `clip_item(boundary, frame)` pushed in the container's frame before its own `Clips`, which are in
   the unit's frame; the two nest, so the unit is drawn in their intersection. A box with no width
   or no height still draws nothing at all, and a unit that wrote no box is still unbounded.
3. `ViewCore::append_seals` (`src/view/view.cpp`): a stamp's items are appended inside the page's
   clip pair rather than after it, or a stamp would be the one thing on the page that the page does
   not bound.

## What the user decided, and what this costs

The earlier decision — recorded in `paint_object`'s comment and pinned by
`layout_does_not_clip_a_unit_to_its_boundary` — was that a `Boundary` places a unit but does not cut
its ink. It rested on two documents: a sample whose four groups are one figure turned 120 degrees
about its own centre, which only coincide because the corner markers straddling the box survive; and
a generator that strokes a path along the path's own bounding rectangle, half of which is outside by
construction.

The user asked for the cut. Both consequences are accepted, and the test and the comment are
rewritten to say the cut is deliberate.

## Tests

- A unit with a `Boundary` is bracketed by one clip pair whose region is its box in page space; a
  unit without one is not.
- A unit inside a composite is cut where the composite put it, not where the page put it.
- A page is bracketed by its own box.
- A stamp lands inside the page's pair.
- Layout tests that are about an object's own ink take the page's pair off with a helper
  (`test::without_page_clip`), so the page bracket does not shift every existing expectation; the
  page bracket has tests of its own.
- The resolution tests look items up by what paints (`drawn_at`/`drawn_count`), not by position in
  the stream, so a unit's new bracket does not move every index; the clip tests still read the
  stream positionally, which is what they are about.
