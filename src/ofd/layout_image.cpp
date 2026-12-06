#include "ofd/layout_internal.hpp"

#include <cmath>
#include <string>

#include "ofd/display_list.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"

namespace ofd {

// One image in its destination rectangle. An OFD image is drawn into the unit square and
// transformed by the object CTM; the Boundary then places it on the page. So a CTM with a
// scale draws that much of the page -- a 20x CTM is a 20 mm picture, and that is how the
// e-invoice's 20 mm QR code is written: the scale *is* the size, and the Boundary agrees with
// it.
//
// A CTM that changes no area is not that. It cannot be the size, because there is nothing to
// size with, so it is a turn of the object's own box -- how a sample writes a mirrored or
// rotated picture into a box it has already sized: `-1 0 0 1 58 0` over a 58 mm wide Boundary
// mirrors the box, translation and all. Reading such a one as the size of the unit square
// leaves a 1 mm speck in the corner, which is what the two documents disagree about: files
// written by generators write the size, files written to test a reader write the turn.
//
// An image object with no ResourceID names nothing the renderer could decode, so it adds
// neither an item nor a request. `Border` is modelled and not drawn.
void PagePainter::paint_image(const schema::ImageObject& image, const Frame& frame) {
  if (!image.resource_id || image.resource_id->empty()) {
    return;
  }
  ImageItem item;
  item.image_index = images_.index_for(*image.resource_id);
  // A mask is a picture file too: the same store reads it, and the renderer cuts the picture
  // with it after decoding both.
  if (image.image_mask && !image.image_mask->empty()) {
    item.mask_index = images_.index_for(*image.image_mask);
  }
  item.opacity = object_opacity(image.alpha);
  Matrix ctm;
  if (image.ctm) {
    ctm = *image.ctm;
  }
  // The linear part's determinant is the area it multiplies: one means the image's own box is
  // what is being turned, anything else means the CTM is the picture's size.
  const float area = ctm.a * ctm.d - ctm.b * ctm.c;
  const bool turns_the_box = std::fabs(std::fabs(area) - 1.0f) <= 1e-4f;
  // What the picture is drawn into, in its own space: its box, or the unit square the CTM
  // scales. Either way the matrix then places it on the page, the Boundary's origin added to the
  // CTM's own translation -- one composition for both readings, so a turn of the box is drawn by
  // the same code that sizes a picture.
  item.dest_w = mm_to_dip(turns_the_box ? image.boundary.w : 1.0f);
  item.dest_h = mm_to_dip(turns_the_box ? image.boundary.h : 1.0f);
  const Frame page = compose(frame, object_frame(image.boundary, image.ctm));
  item.transform[0] = page.a;
  item.transform[1] = page.b;
  item.transform[2] = page.c;
  item.transform[3] = page.d;
  item.transform[4] = mm_to_dip(page.e);
  item.transform[5] = mm_to_dip(page.f);
  list_.items.push_back(item);
}

}  // namespace ofd
