#include "ofd/layout_internal.hpp"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "ofd/content.hpp"
#include "ofd/display_list.hpp"
#include "ofd/paint.hpp"
#include "ofd/path_data.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"

namespace ofd {
namespace {

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

}  // namespace

// `DashPattern` is a whitespace-separated list of dash and gap lengths in millimetres; the
// display list holds DIP. A token that is not a number is skipped, so a damaged list still
// dashes the stroke with the lengths that parsed, and an empty result means a solid
// stroke.
std::vector<float> dash_lengths(std::string_view pattern) {
  std::vector<float> lengths;
  std::size_t index = 0;
  while (index < pattern.size()) {
    if (is_space(pattern[index]) || pattern[index] == ',') {
      ++index;
      continue;
    }
    std::size_t end = index;
    while (end < pattern.size() && !is_space(pattern[end]) && pattern[end] != ',') {
      ++end;
    }
    const char* const first = pattern.data() + index;
    const char* const last = pattern.data() + end;
    float value = 0.0f;
    const std::from_chars_result result = std::from_chars(first, last, value);
    if (result.ec == std::errc{} && result.ptr == last && std::isfinite(value)) {
      lengths.push_back(mm_to_dip(value));
    }
    index = end;
  }
  return lengths;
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

}  // namespace ofd
