#include "ofd/layout.hpp"
#include "ofd/layout_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ofd/color.hpp"
#include "ofd/content.hpp"
#include "ofd/display_list.hpp"
#include "ofd/path_data.hpp"
#include "ofd/resources.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"

namespace ofd {
namespace {

// How deep composites may nest. A composite holds objects, and a hostile document could nest them
// without bound; 32 is far past any real group, where one composite holding another is already
// unusual.
constexpr int kMaxCompositeDepth = 32;

// The region a Boundary clips to, as segments in DIP: a rectangle in the container's own space, put
// on the page by `frame`. Inside a composite that turns its children the rectangle turns with
// them, which is why it is built as four corners rather than as two ranges. A page block's box is
// written in the page's own space, so the default frame -- the identity -- is what it asks for.
ClipItem clip_item(const BBox& box, const Frame& frame = Frame{}) {
  // The boundary is not normalised by content.cpp, so an inverted rectangle (negative width or
  // height) is folded the right way round here -- as the image placement does -- instead of
  // clipping everything away.
  const float left = std::min(box.x, box.x + box.w);
  const float top = std::min(box.y, box.y + box.h);
  const float right = std::max(box.x, box.x + box.w);
  const float bottom = std::max(box.y, box.y + box.h);
  ClipItem clip;
  const float corners[4][2] = {{left, top}, {right, top}, {right, bottom}, {left, bottom}};
  for (int index = 0; index < 4; ++index) {
    const float x = transform_x(frame, corners[index][0], corners[index][1]);
    const float y = transform_y(frame, corners[index][0], corners[index][1]);
    clip.segs.push_back(PathSeg{index == 0 ? PathSeg::Kind::MoveTo : PathSeg::Kind::LineTo,
                                {mm_to_dip(x), mm_to_dip(y)}});
  }
  clip.segs.push_back(PathSeg{PathSeg::Kind::Close, {}});
  return clip;
}

}  // namespace

// One paint as the display list stores it: a solid colour, plus the index of the ramp it also
// carries in DisplayList::gradients (-1 when it is only the colour). The gradient's geometry
// is the object's own frame -- page millimetres from the object's Boundary origin -- so the
// Boundary is added and the CTM is not: a document writes a ramp that sweeps across the page,
// and every object painted with it takes its own slice of that one ramp.
//
// `alpha` is the object's own 0..1 `Alpha`, multiplied into the colour and into every stop of
// the ramp: a foreground watermark is the same paint, laid down this transparent.
int append_paint(DisplayList& list, const Paint& paint, const BBox& boundary, float alpha,
                 const Frame& frame) {
  if (!paint.gradient) {
    return -1;
  }
  const Gradient& source = *paint.gradient;
  GradientItem item;
  item.kind = source.kind == Gradient::Kind::Radial ? GradientItem::Kind::Radial
                                                   : GradientItem::Kind::Axial;
  // The ramp is written in the object's own millimetres, so the container's frame places it: a
  // composite that turns its children turns their ramps with them, and a scaled frame scales the
  // radii the same way it scales the picture.
  item.x0 = mm_to_dip(transform_x(frame, boundary.x + source.start_x, boundary.y + source.start_y));
  item.y0 = mm_to_dip(transform_y(frame, boundary.x + source.start_x, boundary.y + source.start_y));
  item.x1 = mm_to_dip(transform_x(frame, boundary.x + source.end_x, boundary.y + source.end_y));
  item.y1 = mm_to_dip(transform_y(frame, boundary.x + source.end_x, boundary.y + source.end_y));
  const float radius_scale = ctm_scale(frame);
  item.r0 = mm_to_dip(source.start_radius * radius_scale);
  item.r1 = mm_to_dip(source.end_radius * radius_scale);
  item.extend = source.extend;
  for (const GradientStop& stop : source.stops) {
    Color color = stop.color;
    color.alpha *= alpha;
    item.stops.push_back(GradientStopItem{stop.position, to_bgra(color)});
  }
  // Both rasterisers want the stops in order, and neither takes the same position twice: the
  // last stop written at a position wins, which keeps the reading a document's own order gives.
  std::stable_sort(item.stops.begin(), item.stops.end(),
                   [](const GradientStopItem& a, const GradientStopItem& b) {
                     return a.position < b.position;
                   });
  std::vector<GradientStopItem> collapsed;
  for (const GradientStopItem& stop : item.stops) {
    if (!collapsed.empty() && collapsed.back().position == stop.position) {
      collapsed.back() = stop;
      continue;
    }
    collapsed.push_back(stop);
  }
  item.stops = std::move(collapsed);
  list.gradients.push_back(std::move(item));
  return static_cast<int>(list.gradients.size()) - 1;
}

PagePainter::PagePainter(const LayoutInput& in, DisplayList& list)
    : fonts_(in, list), images_(in, list), list_(list), in_(in) {}

// A clip area's text is laid out into a list of its own -- see clip_area_item -- so the glyph
// runs are still built by a function that takes the list it appends to; painting the page's
// text is that function writing to this painter's store and list.
void PagePainter::paint_text(const TextObject& text, const Frame& frame) {
  add_text_runs(text, fonts_, list_, frame);
}

// One path: its segments parsed from the OFD `Data` string and converted to DIP, its paint
// and stroke parameters, and the object CTM for the renderer to apply on top. A path whose
// data yields no segment draws nothing and adds no item.
void PagePainter::paint_path(const PathObject& path, const Frame& frame) {
  std::vector<PathSeg> segs = parse_path_data(path.data);
  if (segs.empty()) {
    return;
  }
  for (PathSeg& seg : segs) {
    // The path's points stay in the object's own space and are converted to DIP only; the
    // Boundary and the CTM travel in the item's transform, which maps them onto the page.
    const int coordinates =
        seg.kind == PathSeg::Kind::Close ? 0 : (seg.kind == PathSeg::Kind::CubicTo ? 6 : 2);
    for (int index = 0; index < coordinates; ++index) {
      seg.x[index] = mm_to_dip(seg.x[index]);
    }
  }

  PathItem item;
  item.segs = std::move(segs);
  // `Alpha` on the unit multiplies both the colour and the ramp, which is what makes a
  // translucent watermark path translucent instead of opaque black.
  const float alpha = object_opacity(path.alpha);
  if (path.fill) {
    item.fill = paint_word(*path.fill, path.alpha);
    item.fill_gradient = append_paint(list_, *path.fill, path.boundary, alpha, frame);
  }
  if (path.stroke) {
    item.stroke = paint_word(*path.stroke, path.alpha);
    item.stroke_gradient = append_paint(list_, *path.stroke, path.boundary, alpha, frame);
  }
  item.even_odd = path.even_odd;
  item.stroke_width_dip = mm_to_dip(path.line_width_mm);
  item.dash = dash_lengths(path.dash_pattern);
  item.dash_offset_dip = mm_to_dip(path.dash_offset_mm);
  item.cap = path.cap;
  item.join = path.join;
  item.miter_limit = path.miter_limit;
  // page = container frame o (Boundary + CTM(local)), the same composition a text code uses: the
  // CTM's linear part rotates or scales the points, the Boundary origin is added after it, and the
  // frame of whatever holds the object places the result -- the identity at the top of a page.
  const Frame page = compose(frame, object_frame(path.boundary, path.ctm));
  item.transform[0] = page.a;
  item.transform[1] = page.b;
  item.transform[2] = page.c;
  item.transform[3] = page.d;
  item.transform[4] = mm_to_dip(page.e);
  item.transform[5] = mm_to_dip(page.f);
  list_.items.push_back(std::move(item));
}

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
// neither an item nor a request.
void PagePainter::paint_image(const ImageObject& image, const Frame& frame) {
  if (image.resource_id.empty()) {
    return;
  }
  ImageItem item;
  item.image_index = images_.index_for(image.resource_id);
  // A mask is a picture file too: the same store reads it, and the renderer cuts the picture
  // with it after decoding both.
  if (!image.mask_id.empty()) {
    item.mask_index = images_.index_for(image.mask_id);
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

// The clip one `ofd:Clip` region describes, in page DIP. 8.4 makes the region the union of its
// areas, so every path becomes one more contour of a single geometry and every text area one more
// run of glyph outlines; wrapping each area in a clip of its own would intersect them instead.
std::optional<ClipItem> PagePainter::clip_area_item(const ClipArea& area, const Frame& frame) {
  ClipItem clip;
  bool all_even_odd = true;
  for (const ClipArea::Area& path : area.paths) {
    std::vector<PathSeg> segs = parse_path_data(path.data);
    if (segs.empty()) {
      continue;
    }
    // The path is drawn where its own numbers put it: a clip is authored inside the object it cuts,
    // in the area's own millimetres, and its Boundary is the extent those numbers describe -- not a
    // box to stretch them into. Scaling the geometry into the Boundary turned a 43 mm ellipse
    // written across an 80 mm area into the whole area, which is what a clipped picture looked like
    // next to a reader that draws it as written.
    const Matrix area_ctm = path.area_ctm.value_or(Matrix{});
    all_even_odd = all_even_odd && path.even_odd;
    for (PathSeg seg : segs) {
      // Close carries no coordinates; the other segments carry one point or, for a cubic, its two
      // control points and its end point.
      const std::size_t values = seg.kind == PathSeg::Kind::CubicTo  ? std::size_t{6}
                                 : seg.kind == PathSeg::Kind::Close ? std::size_t{0}
                                                                    : std::size_t{2};
      for (std::size_t index = 0; index + 1 < values; index += 2) {
        const float placed_x = transform_x(area_ctm, seg.x[index], seg.x[index + 1]);
        const float placed_y = transform_y(area_ctm, seg.x[index], seg.x[index + 1]);
        // The area's coordinates are in the space the object's own numbers are written in, which is
        // what `frame` carries from there to the page: the object's Boundary origin and CTM, and the
        // frame of whatever container holds it. A turned group turns its clip with it.
        seg.x[index] = mm_to_dip(transform_x(frame, placed_x, placed_y));
        seg.x[index + 1] = mm_to_dip(transform_y(frame, placed_x, placed_y));
      }
      clip.segs.push_back(seg);
    }
  }
  // A text area is a text object whose glyph outlines are the region: it is laid out exactly as the
  // painted text is, so the outline cuts where the letters are.
  for (const ClipText& text : area.texts) {
    TextObject object;
    object.font_id = text.font_id;
    object.boundary = text.boundary;
    // A clip area's text always states its region: the glyphs are the region, and a box of no size
    // has no glyphs to contribute -- the same rule the painted text follows.
    object.has_boundary = true;
    object.size_mm = text.size_mm;
    object.weight = text.weight;
    object.italic = text.italic;
    object.hscale = text.hscale;
    object.read_direction = text.read_direction;
    object.char_direction = text.char_direction;
    object.ctm = text.ctm;
    object.codes = text.codes;
    object.glyph_maps = text.glyph_maps;
    DisplayList runs;
    add_text_runs(object, fonts_, runs, frame);
    for (auto& item : runs.items) {
      if (auto* run = std::get_if<GlyphRunItem>(&item)) {
        clip.texts.push_back(std::move(*run));
      }
    }
  }
  if (clip.segs.empty() && clip.texts.empty()) {
    return std::nullopt;
  }
  // The areas of one clip are unioned, and a union of overlapping contours is what a winding rule
  // fills; even-odd would punch the overlap out. It is kept for the single area that asks for it,
  // which is the shape a document writes for a ring.
  clip.even_odd = all_even_odd && clip.texts.empty() && clip.segs.size() > 0;
  return clip;
}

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

DisplayList layout_page(const LayoutInput& in) {
  DisplayList list;
  if (in.content == nullptr) {
    return list;
  }

  const PageContent& content = *in.content;
  // Content.xml states the page size in its own PhysicalBox; a page whose box cannot be
  // read (or reads as non-positive) falls back to the size Document.xml declares.
  const float width_mm =
      content.width_mm > 0 ? content.width_mm : (in.page == nullptr ? 0.0f : in.page->width_mm);
  const float height_mm =
      content.height_mm > 0 ? content.height_mm : (in.page == nullptr ? 0.0f : in.page->height_mm);
  list.width_dip = mm_to_dip(width_mm);
  list.height_dip = mm_to_dip(height_mm);

  PagePainter painter(in, list);
  // GB/T 33190-2016 图16: each slot is painted bottom to top -- the template of the slot, then
  // the page's own layers of it. Background first, Foreground last, so a foreground template (a
  // stamp) or a foreground layer stays over the body however the document orders it.
  const std::pair<PaintOrder, const PageContent*> slots[] = {
      {PaintOrder::Background, in.background_template},
      {PaintOrder::Body, in.body_template},
      {PaintOrder::Foreground, in.foreground_template},
  };
  for (const auto& [slot, template_content] : slots) {
    if (template_content != nullptr) {
      painter.paint_layers(*template_content, std::nullopt);
    }
    painter.paint_layers(content, slot);
  }
  return list;
}

}  // namespace ofd
