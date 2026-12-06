#include "ofd/layout_internal.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "ofd/color.hpp"
#include "ofd/content.hpp"
#include "ofd/display_list.hpp"
#include "ofd/paint.hpp"
#include "ofd/path_data.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"

namespace ofd {

// The same product for a paint an object strokes or fills with, and for an image's opacity.
// `Alpha` belongs to the graphic unit, not to the colour: 表34 gives every unit the attribute.
std::uint32_t paint_word(const Paint& paint, int alpha) {
  Color color = paint.color;
  color.alpha *= static_cast<float>(alpha) / 255.0f;
  return to_bgra(color);
}

float object_opacity(int alpha) {
  return std::clamp(static_cast<float>(alpha) / 255.0f, 0.0f, 1.0f);
}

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

// The region a Boundary clips to, as segments in DIP: a rectangle in the container's own space, put
// on the page by `frame`. Inside a composite that turns its children the rectangle turns with
// them, which is why it is built as four corners rather than as two ranges. A page block's box is
// written in the page's own space, so the default frame -- the identity -- is what it asks for.
ClipItem clip_item(const BBox& box, const Frame& frame) {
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

}  // namespace ofd
