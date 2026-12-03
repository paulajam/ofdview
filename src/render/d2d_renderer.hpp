#pragma once

// The Direct2D renderer: turns a platform-independent DisplayList into Direct2D draw
// calls. Paths, clip regions, text runs and images are drawn here.

#include <stdexcept>

#include "ofd/display_list.hpp"
#include "render/d2d_device.hpp"

struct ID2D1RenderTarget;

namespace ofd::render {

class FontProvider;
class ImageCache;

// Anything the renderer cannot carry on from: a bad argument, or a Direct2D call that
// failed -- including a target that has to be recreated after a device-lost.
class RenderError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class D2dRenderer {
 public:
  // `fonts` maps a GlyphRunItem's characters to glyphs, and is handed the list's embedded
  // fonts before the runs are drawn. Without one, text items are skipped -- embedded fonts
  // included -- and the rest of the page still draws. `images` decodes and remembers the
  // bitmaps ImageItems place; without one, image items are skipped for the same reason.
  // Its bitmaps belong to `dev`, so they only draw onto a target built from that same
  // device -- its context, in practice -- and a target of another resource domain, such as
  // a WIC bitmap render target, refuses them.
  explicit D2dRenderer(D2dDevice& dev, FontProvider* fonts = nullptr,
                       ImageCache* images = nullptr);

  // Draws the whole list onto `target`, which must already be inside a draw session: the
  // caller owns BeginDraw/EndDraw, because only it knows when the session has to end -- a
  // paint handler to detect a lost device, an exporter to finish the file.
  //
  // `scale` maps display-list DIP to target pixels, so 1 draws one DIP per pixel and a
  // canvas of `width_dip` by `height_dip` needs a target of `width_dip * scale` by
  // `height_dip * scale` pixels. The target's incoming transform is restored afterwards.
  //
  // Throws RenderError on failure. A target that failed mid-list is left as it is -- open
  // layers are not unwound -- so the caller ends the session and throws the target away
  // rather than drawing on.
  void draw(const ofd::DisplayList& list, ID2D1RenderTarget* target, float scale = 1.0f);

 private:
  D2dDevice& device_;
  FontProvider* fonts_;
  ImageCache* images_;
};

}  // namespace ofd::render
