#include "ofd/layout_internal.hpp"

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "ofd/display_list.hpp"
#include "ofd/paint.hpp"
#include "ofd/path_data.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"

namespace ofd {

// `DashPattern` is a list of dash and gap lengths in millimetres; the display list holds DIP.
std::vector<float> dash_lengths(const std::vector<float>& dash_mm) {
  std::vector<float> lengths;
  lengths.reserve(dash_mm.size());
  for (const float length : dash_mm) {
    lengths.push_back(mm_to_dip(length));
  }
  return lengths;
}

// One path: its segments parsed from the OFD `AbbreviatedData` string and converted to DIP, its
// paint and stroke parameters, and the object CTM for the renderer to apply on top. A path whose
// data yields no segment draws nothing and adds no item.
void PagePainter::paint_path(const schema::PathObject& path, const Frame& frame,
                             const DrawParamRes* inherited) {
  std::vector<PathSeg> segs = parse_path_data(path.abbreviated_data);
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

  const ResolvedPen pen = resolved_pen(path, path.stroke_color, path.fill_color, inherited, in_.res);
  // 表 35: `Stroke` defaults to true and its colour to black, so a path with no colour at all is
  // still drawn in the default ink -- real e-invoices lean on this. `Fill` defaults to false, so a
  // FillColor written without the flag is a colour the file wrote and did not ask to show. A stroke
  // needs a width as well as a switch: `LineWidth` is the pen's own size, and a pen of no width
  // (zero, or a damaged negative) draws nothing in either rasteriser, so the item carries no stroke
  // at all rather than a paint the renderer can only discard.
  const bool strokes = path.stroke.value_or(true) && pen.line_width_mm > 0.0f;
  std::optional<Paint> stroke = strokes ? pen.stroke : std::nullopt;
  std::optional<Paint> fill = path.fill.value_or(false) ? pen.fill : std::nullopt;
  // A path that carries a paint of its own is drawn in that paint rather than in a pen nobody
  // named; a stroke with no colour anywhere is the default black ink.
  if (!stroke && !fill && strokes) {
    stroke = Paint{};
  }

  PathItem item;
  item.segs = std::move(segs);
  // `Alpha` on the unit multiplies both the colour and the ramp, which is what makes a
  // translucent watermark path translucent instead of opaque black.
  const float alpha = object_opacity(path.alpha);
  if (fill) {
    item.fill = paint_word(*fill, path.alpha);
    item.fill_gradient = append_paint(list_, *fill, path.boundary, alpha, frame);
  }
  if (stroke) {
    item.stroke = paint_word(*stroke, path.alpha);
    item.stroke_gradient = append_paint(list_, *stroke, path.boundary, alpha, frame);
  }
  item.even_odd = path.rule == schema::FillRule::EvenOdd;
  item.stroke_width_dip = mm_to_dip(pen.line_width_mm);
  item.dash = dash_lengths(pen.dash_mm);
  item.dash_offset_dip = mm_to_dip(pen.dash_offset_mm);
  item.cap = pen.cap;
  item.join = pen.join;
  item.miter_limit = pen.miter_limit;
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

}  // namespace ofd
