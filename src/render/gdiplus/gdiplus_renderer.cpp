#include "render/gdiplus/gdiplus_renderer.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <variant>
#include <vector>

#include "render/gdiplus/gdiplus_images.hpp"

namespace ofd::render {
namespace {

// The display list carries 0xAARRGGBB -- alpha in the top byte, then red, green and blue -- and
// GDI+'s colour takes the four components separately.
Gdiplus::Color color_from_word(std::uint32_t word) noexcept {
  return Gdiplus::Color(static_cast<BYTE>(word >> 24), static_cast<BYTE>(word >> 16),
                        static_cast<BYTE>(word >> 8), static_cast<BYTE>(word));
}

// Malformed input from a damaged document can parse to coordinates no rasteriser should see; such
// an item is dropped rather than fed to GDI+.
bool all_finite(const std::vector<PathSeg>& segs) {
  for (const PathSeg& seg : segs) {
    for (const float coordinate : seg.x) {
      if (!std::isfinite(coordinate)) {
        return false;
      }
    }
  }
  return true;
}

// The CTM is part of the same guard: a non-finite matrix turns every point it touches into a NaN.
bool all_finite(const float (&transform)[6]) {
  for (const float value : transform) {
    if (!std::isfinite(value)) {
      return false;
    }
  }
  return true;
}

// A dash pattern GDI+ accepts: it refuses zero, negative and non-finite lengths, and a damaged
// document can write any of them. An unusable pattern leaves the stroke solid.
bool dash_is_usable(const std::vector<float>& dash) {
  for (const float length : dash) {
    if (!std::isfinite(length) || length <= 0.0f) {
      return false;
    }
  }
  return true;
}

// Builds the item's segments as one path, the way the Direct2D renderer builds the same input: a
// figure starts where the list first puts a point, and a figure the item leaves open stays open --
// the fill rule closes it implicitly when filled, and a stroke correctly leaves it open. A segment
// that arrives outside any figure starts one at its own first point.
bool build_path(const std::vector<PathSeg>& segs, bool even_odd, Gdiplus::GraphicsPath* path) {
  path->SetFillMode(even_odd ? Gdiplus::FillModeAlternate : Gdiplus::FillModeWinding);

  Gdiplus::PointF current;
  bool figure_open = false;
  // GDI+ has no "move to": a figure begins with the first point added to it. The flag is what
  // keeps CloseFigure off a figure that holds no point, which GDI+ refuses -- and a path stamped
  // with one failure would take the whole item with it.
  bool figure_has_points = false;

  for (const PathSeg& seg : segs) {
    switch (seg.kind) {
      case PathSeg::Kind::MoveTo:
        path->StartFigure();
        current = Gdiplus::PointF(seg.x[0], seg.x[1]);
        figure_open = true;
        figure_has_points = false;
        break;
      case PathSeg::Kind::LineTo: {
        const Gdiplus::PointF end(seg.x[0], seg.x[1]);
        if (figure_open) {
          path->AddLine(current, end);
          figure_has_points = true;
        } else {
          path->StartFigure();
          figure_open = true;
          figure_has_points = false;
        }
        current = end;
        break;
      }
      case PathSeg::Kind::CubicTo: {
        const Gdiplus::PointF control1(seg.x[0], seg.x[1]);
        const Gdiplus::PointF control2(seg.x[2], seg.x[3]);
        const Gdiplus::PointF end(seg.x[4], seg.x[5]);
        if (!figure_open) {
          path->StartFigure();
          figure_open = true;
          current = control1;
        }
        path->AddBezier(current, control1, control2, end);
        current = end;
        figure_has_points = true;
        break;
      }
      case PathSeg::Kind::Close:
        if (figure_open && figure_has_points) {
          path->CloseFigure();
        }
        figure_open = false;
        figure_has_points = false;
        break;
    }
  }
  return path->GetLastStatus() == Gdiplus::Ok;
}

// The stroke's caps, joins and dash pattern. GDI+'s custom dash lengths are multiples of the pen
// width, not DIP, and the display list's `dash` is in the same object DIP as that width -- so the
// multiple is the ratio of the two. The item's matrix scales the geometry, the pen width and the
// dashes together, which is what keeps a dash as long relative to the line as the document wrote
// it, however the object is scaled. The caller has already established that the width is finite
// and positive. False means the pen carries no stroke the item asked for.
bool apply_stroke_style(Gdiplus::Pen& pen, const PathItem& item) {
  const Gdiplus::LineCap cap = item.round_cap ? Gdiplus::LineCapRound : Gdiplus::LineCapFlat;
  const Gdiplus::DashCap dash_cap =
      item.round_cap ? Gdiplus::DashCapRound : Gdiplus::DashCapFlat;
  pen.SetLineCap(cap, cap, dash_cap);
  pen.SetLineJoin(item.round_join ? Gdiplus::LineJoinRound : Gdiplus::LineJoinMiter);
  pen.SetMiterLimit(10.0f);  // the SVG and OFD default

  if (item.dash.empty() || !dash_is_usable(item.dash)) {
    return true;
  }
  std::vector<Gdiplus::REAL> dashes;
  dashes.reserve(item.dash.size() * 2);
  for (const float length : item.dash) {
    // A width small enough to be a denormal turns the ratio into an infinity, which is not a dash
    // length any rasteriser accepts. The Direct2D renderer drops the same stroke when its own
    // width overflows, so an item that cannot be stroked as written leaves its fill and no stroke
    // rather than whatever GDI+ would draw with a pattern it refused.
    const float multiple = length / item.stroke_width_dip;
    if (!std::isfinite(multiple)) {
      return false;
    }
    dashes.push_back(multiple);
  }
  // A dash array alternates dash and gap, so an odd list is a cycle of its whole length --
  // `4 2 1` is on 4, off 2, on 1, and then from the top again. Repeating the array inside itself
  // keeps that cycle whatever pairing is read into it, and is what the Direct2D renderer does with
  // the same list.
  if (dashes.size() % 2 != 0) {
    const std::size_t count = dashes.size();
    for (std::size_t index = 0; index < count; ++index) {
      dashes.push_back(dashes[index]);
    }
  }
  return pen.SetDashPattern(dashes.data(), static_cast<INT>(dashes.size())) == Gdiplus::Ok;
}

void draw_path(Gdiplus::Graphics& graphics, const PathItem& item) {
  if (item.segs.empty() || !all_finite(item.segs) || !all_finite(item.transform) ||
      (!item.fill && !item.stroke)) {
    return;
  }

  // A pen of no width is a hairline in GDI+: one pixel whatever the page's scale, and any dash
  // length would be a division by zero. A stroke with no usable width still leaves the fill.
  const bool stroke =
      item.stroke && std::isfinite(item.stroke_width_dip) && item.stroke_width_dip > 0.0f;

  Gdiplus::GraphicsPath path;
  if (!build_path(item.segs, item.even_odd, &path)) {
    return;
  }

  // The item's matrix is the SVG (a b c d e f), which is GDI+'s (m11 m12 m21 m22 dx dy): points
  // stay in the object's own space and the matrix carries them, the stroke width and the dashes
  // into the page DIP the caller's transform expects. Prepending it puts the item inside the
  // caller's page placement rather than replacing it.
  Gdiplus::Matrix previous;
  if (graphics.GetTransform(&previous) != Gdiplus::Ok) {
    return;
  }
  const Gdiplus::Matrix transform(item.transform[0], item.transform[1], item.transform[2],
                                  item.transform[3], item.transform[4], item.transform[5]);
  if (graphics.MultiplyTransform(&transform, Gdiplus::MatrixOrderPrepend) != Gdiplus::Ok) {
    return;
  }

  if (item.fill) {
    Gdiplus::SolidBrush brush(color_from_word(*item.fill));
    if (brush.GetLastStatus() == Gdiplus::Ok) {
      static_cast<void>(graphics.FillPath(&brush, &path));
    }
  }
  if (stroke) {
    Gdiplus::SolidBrush brush(color_from_word(*item.stroke));
    if (brush.GetLastStatus() == Gdiplus::Ok) {
      Gdiplus::Pen pen(&brush, item.stroke_width_dip);
      if (pen.GetLastStatus() == Gdiplus::Ok && apply_stroke_style(pen, item)) {
        static_cast<void>(graphics.DrawPath(&pen, &path));
      }
    }
  }

  // The item's matrix belongs to this item alone: the next one composes its own onto the page.
  static_cast<void>(graphics.SetTransform(&previous));
}

// One picture, stretched over its boundary and turned by the object CTM, the way the Direct2D
// renderer draws the same item: the whole decoded picture is mapped onto the destination
// rectangle, so one smaller than its box is scaled up rather than tiled, and nothing of it is
// cropped.
void draw_image(Gdiplus::Graphics& graphics, GdiPlusImages& images, const DisplayList& list,
                const ImageItem& item) {
  if (!all_finite(item.transform) || !std::isfinite(item.dest_x) ||
      !std::isfinite(item.dest_y) || !std::isfinite(item.dest_w) ||
      !std::isfinite(item.dest_h)) {
    return;
  }
  if (item.image_index < 0 ||
      static_cast<std::size_t>(item.image_index) >= list.images.size()) {
    return;
  }
  // A boundary with no area paints nothing, and so does a picture the cache could not decode: the
  // page keeps the rest of its content either way.
  if (item.dest_w == 0.0f || item.dest_h == 0.0f) {
    return;
  }

  const ImageRequest& request = list.images[static_cast<std::size_t>(item.image_index)];
  Gdiplus::Image* const image = images.get(request.resource_id, request.bytes);
  if (image == nullptr) {
    return;
  }

  // A Boundary is a corner and two lengths, and a damaged document can write a negative one;
  // folding the two corners into left/top/right/bottom keeps the rectangle drawable without moving
  // it. The picture's own mirroring comes from its CTM, never from the sign of the boundary.
  const float other_x = item.dest_x + item.dest_w;
  const float other_y = item.dest_y + item.dest_h;
  const float left = item.dest_w < 0.0f ? other_x : item.dest_x;
  const float top = item.dest_h < 0.0f ? other_y : item.dest_y;
  const float right = item.dest_w < 0.0f ? item.dest_x : other_x;
  const float bottom = item.dest_h < 0.0f ? item.dest_y : other_y;
  if (!(right > left) || !(bottom > top)) {
    return;
  }

  // The item's matrix goes inside the caller's page placement rather than replacing it, exactly as
  // it does for a path: the rectangle stays in the list's own DIP space and the matrix carries it
  // onto the page.
  Gdiplus::Matrix previous;
  if (graphics.GetTransform(&previous) != Gdiplus::Ok) {
    return;
  }
  const Gdiplus::Matrix transform(item.transform[0], item.transform[1], item.transform[2],
                                  item.transform[3], item.transform[4], item.transform[5]);
  if (graphics.MultiplyTransform(&transform, Gdiplus::MatrixOrderPrepend) != Gdiplus::Ok) {
    static_cast<void>(graphics.SetTransform(&previous));
    return;
  }

  // A picture GDI+ refuses costs this item alone: the items after it still draw.
  static_cast<void>(
      graphics.DrawImage(image, Gdiplus::RectF(left, top, right - left, bottom - top)));

  // The item's matrix belongs to this item alone: the next one composes its own onto the page.
  static_cast<void>(graphics.SetTransform(&previous));
}

// Pushes one clip region, recording the state it was saved in so a later pop -- or the end of the
// list -- can restore it. A clip's segments are page DIP like every other figure here, so they are
// clipped under the caller's transform.
void push_clip(Gdiplus::Graphics& graphics, const ClipItem& item,
               std::vector<Gdiplus::GraphicsState>& clips) {
  const Gdiplus::GraphicsState state = graphics.Save();

  // A clip is the boundary its content must stay inside, so a clip whose geometry cannot be built
  // -- empty, or carrying a coordinate no rasteriser should see -- becomes an empty region that
  // paints nothing. Leaving the content unclipped would show it outside the boundary, which is the
  // one answer a clip must never give.
  Gdiplus::GraphicsPath path;
  bool usable = !item.segs.empty() && all_finite(item.segs);
  if (usable) {
    usable = build_path(item.segs, item.even_odd, &path) && path.GetPointCount() > 0;
  }
  const Gdiplus::RectF empty_region(0.0f, 0.0f, 0.0f, 0.0f);
  // A clip that could not be pushed masks everything as well, for the same reason: the content it
  // was meant to bound must not appear unclipped.
  if (!usable || graphics.SetClip(&path, Gdiplus::CombineModeIntersect) != Gdiplus::Ok) {
    static_cast<void>(graphics.SetClip(empty_region, Gdiplus::CombineModeIntersect));
  }
  clips.push_back(state);
}

}  // namespace

void draw_list(Gdiplus::Graphics& graphics, const ofd::DisplayList& list, float scale,
               GdiPlusImages& images) {
  // Paths, clips and pictures are laid out in DIP and the caller's transform already maps that to
  // pixels, so this half of the renderer has nothing of its own to scale.
  static_cast<void>(scale);

  // The open clips, innermost last. Popping is driven by this stack rather than by the item stream
  // alone, so a ClipPopItem with nothing to pop is ignored and a clip left open at the end of the
  // list is still closed before the caller draws anything else.
  std::vector<Gdiplus::GraphicsState> clips;
  for (const auto& item : list.items) {
    if (const auto* path = std::get_if<PathItem>(&item)) {
      draw_path(graphics, *path);
    } else if (const auto* image = std::get_if<ImageItem>(&item)) {
      draw_image(graphics, images, list, *image);
    } else if (const auto* clip = std::get_if<ClipItem>(&item)) {
      push_clip(graphics, *clip, clips);
    } else if (std::holds_alternative<ClipPopItem>(item)) {
      if (!clips.empty()) {
        static_cast<void>(graphics.Restore(clips.back()));
        clips.pop_back();
      }
    }
  }
  while (!clips.empty()) {
    static_cast<void>(graphics.Restore(clips.back()));
    clips.pop_back();
  }
}

}  // namespace ofd::render
