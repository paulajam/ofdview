#pragma once

// Offscreen pixel testing: render a display list into a WIC bitmap and read the pixels
// back. The point is to check what the renderer actually put on the surface, not what
// calls it made, so a test can assert "the centre of that rectangle is red" without a
// window, a swap chain or a GPU.

#include <cstdint>
#include <vector>

#include "ofd/display_list.hpp"

namespace ofd::render {
class FontProvider;
}

namespace ofd::test {

// One rendered canvas. `px` holds `h` rows of `w` pixels, four bytes each in the
// premultiplied blue, green, red, alpha order a 32bppPBGRA WIC surface stores -- the same
// byte order as the 0xAARRGGBB words the display list carries.
struct Bitmap {
  int w{0};
  int h{0};
  std::vector<std::uint8_t> px;

  // The four bytes of pixel (x, y), or nullptr outside the canvas.
  const std::uint8_t* at(int x, int y) const;
};

// Draws `list` into a 32bppPBGRA WIC bitmap of `width_dip * scale` by `height_dip * scale`
// pixels, cleared to opaque white first, and copies the result out. `fonts` is the provider
// the text runs are shaped with; without one, text items are skipped. Throws
// std::runtime_error when the target or the read-back fails.
Bitmap render_display_list(const ofd::DisplayList& list, float scale,
                           ofd::render::FontProvider* fonts = nullptr);

// Number of pixels whose red, green and blue channels are all within `tol` of the given
// values. Alpha is not compared: the canvas starts opaque white and stays opaque.
int count_pixels_near(const Bitmap& b, std::uint8_t r, std::uint8_t g, std::uint8_t bl, int tol);

}  // namespace ofd::test
