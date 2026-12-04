#pragma once

// The GDI+ renderer: turns a platform-independent DisplayList into GDI+ draw calls, one page at a
// time. Paths, the clip regions they sit inside and the pictures it places are drawn here; the
// backend owns the surface the calls land on and the page's place on it.
//
// Everything is drawn in display-list DIP: the caller sets a transform on `graphics` that maps DIP
// to the surface's pixels, and each item's own matrix is composed on top of it and taken off again.
// GDI+'s page unit must therefore be UnitPixel -- what a transform set by the backend's canvas
// helper is measured in.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// gdiplus.h wants the OLE interfaces -- IStream, PROPID -- that WIN32_LEAN_AND_MEAN leaves out of
// windows.h.
#include <objidl.h>
#include <propidl.h>

#include <gdiplus.h>

#include "ofd/display_list.hpp"

namespace ofd::render {

class GdiPlusImages;
class GdiPlusFonts;

// Draws the list's paths, clips, pictures and text into `graphics`, whose transform already maps
// display-list DIP to pixels. `images` is the cache the image items are decoded through, and `fonts`
// the store the text runs resolve their faces in -- which is also where the list's embedded fonts are
// registered. `scale` is the DIP-to-pixel factor that transform carries: paths, clips, pictures and
// text are laid out in DIP and are scaled by the transform, so they need nothing from it -- it is what
// the items whose geometry arrives in pixels will be measured with.
//
// An item that cannot be drawn -- a coordinate no rasteriser should see, a picture that cannot be
// decoded, a run no face can draw, or a GDI+ call that refuses it -- is dropped, and the items after
// it still draw: a damaged item must never cost the page around it. A clip left open at the end of the
// list is closed here, so an unbalanced list never leaks a clip into whatever the caller draws next.
void draw_list(Gdiplus::Graphics& graphics, const ofd::DisplayList& list, float scale,
               GdiPlusImages& images, GdiPlusFonts& fonts);

}  // namespace ofd::render
