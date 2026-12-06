#include "ofd/layout_internal.hpp"

#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include "ofd/content.hpp"
#include "ofd/display_list.hpp"
#include "ofd/types.hpp"

namespace ofd {

// One object's clips and its own box, whichever kind it is -- a composite included, since a group is
// a graphic unit like any other and 表 34 gives it the same three attributes.
const std::vector<ClipArea>& object_clips(const ContentObject& object) {
  static const std::vector<ClipArea> kNone;
  if (const TextObject* text = std::get_if<TextObject>(&object)) {
    return text->clips;
  }
  if (const PathObject* path = std::get_if<PathObject>(&object)) {
    return path->clips;
  }
  if (const ImageObject* image = std::get_if<ImageObject>(&object)) {
    return image->clips;
  }
  if (const std::shared_ptr<CompositeObject>* composite =
          std::get_if<std::shared_ptr<CompositeObject>>(&object)) {
    return (*composite)->clips;
  }
  return kNone;
}

const BBox& object_boundary(const ContentObject& object) {
  static const BBox kNone;
  if (const TextObject* text = std::get_if<TextObject>(&object)) {
    return text->boundary;
  }
  if (const PathObject* path = std::get_if<PathObject>(&object)) {
    return path->boundary;
  }
  if (const ImageObject* image = std::get_if<ImageObject>(&object)) {
    return image->boundary;
  }
  if (const std::shared_ptr<CompositeObject>* composite =
          std::get_if<std::shared_ptr<CompositeObject>>(&object)) {
    return (*composite)->boundary;
  }
  return kNone;
}

std::optional<Matrix> object_ctm(const ContentObject& object) {
  if (const TextObject* text = std::get_if<TextObject>(&object)) {
    return text->ctm;
  }
  if (const PathObject* path = std::get_if<PathObject>(&object)) {
    return path->ctm;
  }
  if (const ImageObject* image = std::get_if<ImageObject>(&object)) {
    return image->ctm;
  }
  if (const std::shared_ptr<CompositeObject>* composite =
          std::get_if<std::shared_ptr<CompositeObject>>(&object)) {
    return (*composite)->ctm;
  }
  return std::nullopt;
}

bool object_has_boundary(const ContentObject& object) {
  if (const TextObject* text = std::get_if<TextObject>(&object)) {
    return text->has_boundary;
  }
  if (const PathObject* path = std::get_if<PathObject>(&object)) {
    return path->has_boundary;
  }
  if (const ImageObject* image = std::get_if<ImageObject>(&object)) {
    return image->has_boundary;
  }
  if (const std::shared_ptr<CompositeObject>* composite =
          std::get_if<std::shared_ptr<CompositeObject>>(&object)) {
    return (*composite)->has_boundary;
  }
  return false;
}

// Paints one object in the frame of the container that holds it: its own box and clips bracket it,
// and its coordinates are read in that container's space. A composite then paints its children in
// the frame its own Boundary and CTM make, which is how a group of groups composes.
void PagePainter::paint_object(const ContentObject& object, const Frame& frame, int depth) {
  const std::vector<ClipArea>& clips = object_clips(object);
  const BBox& boundary = object_boundary(object);
  const bool has_boundary = object_has_boundary(object);
  // A Boundary places the unit and says how large it is; it does not cut the ink off at its edge.
  // Two documents say so. A sample's four groups are one figure turned 120 degrees about its own
  // centre, and they can only coincide if the corner markers that straddle the box survive -- a
  // clip cuts a circle into a dome, and a different dome on every turn. And a stroke drawn along a
  // path's own bounding rectangle has half its width outside that rectangle by construction, which
  // is how a generator writes a pen, not a mistake to trim.
  //
  // What a box with no width or no height still means is "nowhere to show anything": a sample
  // carries such a text object as a trap for readers that place it by its TextCode alone, and the
  // reference render of that page has no ink there. The attribute is optional, and a unit the file
  // left it off draws to its own edge.
  if (has_boundary && (boundary.w <= 0.0f || boundary.h <= 0.0f)) {
    return;
  }
  // An object's own `Clips` are written in its own space, so they are placed by the same frame its
  // content is: the Boundary origin and CTM inside, the container's frame outside.
  const Frame own = compose(frame, object_frame(boundary, object_ctm(object)));
  int pushed = 0;
  for (const ClipArea& area : clips) {
    if (const std::optional<ClipItem> clip = clip_area_item(area, own)) {
      list_.items.push_back(*clip);
      ++pushed;
    }
  }
  if (const TextObject* text = std::get_if<TextObject>(&object)) {
    paint_text(*text, frame);
  } else if (const PathObject* path = std::get_if<PathObject>(&object)) {
    paint_path(*path, frame);
  } else if (const ImageObject* image = std::get_if<ImageObject>(&object)) {
    paint_image(*image, frame);
  } else if (const std::shared_ptr<CompositeObject>* composite =
                 std::get_if<std::shared_ptr<CompositeObject>>(&object)) {
    if (*composite != nullptr && depth < kMaxCompositeDepth) {
      const Frame inner =
          compose(frame, object_frame((*composite)->boundary, (*composite)->ctm));
      for (const ContentObject& child : (*composite)->objects) {
        paint_object(child, inner, depth + 1);
      }
    }
  }
  for (; pushed > 0; --pushed) {
    list_.items.push_back(ClipPopItem{});
  }
}

// Appends one layer's items in paint order, bracketing a clipped layer with its clip pair.
// `slot` selects the layers of one `Type`; no slot paints every layer in document order, which
// is what a template page's own content asks for (its layers keep their internal order).
void PagePainter::paint_layers(const PageContent& content, std::optional<PaintOrder> slot) {
  for (const Layer& layer : content.layers) {
    if (slot && layer.order != *slot) {
      continue;
    }
    // A layer whose PageBlock carried a Boundary is bracketed by a clip pair, so a page
    // of several blocks nests them in paint order: the pop always follows the items the
    // push covers. A page block's box is written in the page's own space, so its frame is the
    // identity however deep the layers nest.
    if (layer.clip) {
      list_.items.push_back(clip_item(*layer.clip));
    }
    for (const ContentObject& object : layer.objects) {
      paint_object(object, Frame{}, 0);
    }
    if (layer.clip) {
      list_.items.push_back(ClipPopItem{});
    }
  }
}

}  // namespace ofd
