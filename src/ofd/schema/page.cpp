#include "ofd/schema/page.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ofd::schema {
namespace {

// `Alpha` is 0-255 in every type that carries it. A value outside that is a Warning and the
// schema default, never a negative opacity the renderer would have to guess at.
int read_alpha(const Ctx& ctx, pugi::xml_node node, int fallback) {
  const std::optional<int> alpha = attr_int(ctx, node, "Alpha");
  if (!alpha) {
    return fallback;
  }
  if (*alpha < 0 || *alpha > 255) {
    if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@Alpha",
                           "transparency " + std::to_string(*alpha) + " is outside 0..255");
    }
    return fallback;
  }
  return *alpha;
}

// `Extend` is 0..3 in a gradient (表 29). An unknown value keeps 0, "do not extend".
int read_extend(const Ctx& ctx, pugi::xml_node node, int fallback) {
  const std::optional<int> extend = attr_int(ctx, node, "Extend");
  if (!extend) {
    return fallback;
  }
  if (*extend < 0 || *extend > 3) {
    if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@Extend",
                           "extend " + std::to_string(*extend) + " is outside 0..3");
    }
    return fallback;
  }
  return *extend;
}

// One of CT_GraphicUnit's enumerated attributes. The schema's own spellings only; anything else is
// a Warning and "not written", so the draw parameter and then the OFD default answer.
template <typename Enum, typename Lookup>
std::optional<Enum> read_enum(const Ctx& ctx, pugi::xml_node node, std::string_view name,
                              std::string_view allowed, Lookup lookup) {
  const std::optional<std::string> text = attr_string(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  if (const std::optional<Enum> value = lookup(*text)) {
    return value;
  }
  if (ctx.diagnostics != nullptr) {
    ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@" + std::string(name),
                         "\"" + *text + "\" is not one of " + std::string(allowed));
  }
  return std::nullopt;
}

std::optional<CapStyle> cap_of(std::string_view text) {
  if (text == "Butt") {
    return CapStyle::Butt;
  }
  if (text == "Round") {
    return CapStyle::Round;
  }
  if (text == "Square") {
    return CapStyle::Square;
  }
  return std::nullopt;
}

std::optional<JoinStyle> join_of(std::string_view text) {
  if (text == "Miter") {
    return JoinStyle::Miter;
  }
  if (text == "Round") {
    return JoinStyle::Round;
  }
  if (text == "Bevel") {
    return JoinStyle::Bevel;
  }
  return std::nullopt;
}

std::optional<MapType> map_type_of(std::string_view text) {
  if (text == "Direct") {
    return MapType::Direct;
  }
  if (text == "Repeat") {
    return MapType::Repeat;
  }
  if (text == "Reflect") {
    return MapType::Reflect;
  }
  return std::nullopt;
}

std::optional<ColorValue> read_back_color(const Ctx& ctx, pugi::xml_node parent) {
  const pugi::xml_node node = child(ctx, parent, "BackColor");
  if (!node) {
    return std::nullopt;
  }
  const CT_Color color = read_color(child_ctx(ctx, "BackColor"), node);
  return ColorValue(color);
}

// One gradient's `Segment` children, each with its `Position` and its basic `Color`. A segment
// whose colour cannot be read is dropped; a ramp left with fewer than two stops is not a ramp, and
// the warning says so.
std::vector<GradientStop> read_gradient_stops(const Ctx& ctx, pugi::xml_node gradient) {
  std::vector<GradientStop> stops;
  const std::vector<pugi::xml_node> segments = children(ctx, gradient, "Segment");
  for (std::size_t index = 0; index < segments.size(); ++index) {
    const Ctx segment_ctx = child_ctx(ctx, "Segment", index + 1);
    GradientStop stop;
    stop.position = attr_real(segment_ctx, segments[index], "Position");
    const pugi::xml_node color = child(segment_ctx, segments[index], "Color");
    if (!color) {
      if (ctx.diagnostics != nullptr) {
        ctx.diagnostics->add(Diagnostic::Severity::Warning, segment_ctx.path,
                             "a gradient segment without a Color is dropped");
      }
      continue;
    }
    stop.color = read_color(child_ctx(segment_ctx, "Color"), color);
    stops.push_back(std::move(stop));
  }
  return stops;
}

bool needs_two_stops(const Ctx& ctx, const std::vector<GradientStop>& stops,
                     std::string_view kind) {
  if (stops.size() >= 2) {
    return true;
  }
  if (ctx.diagnostics != nullptr) {
    ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path,
                         "an " + std::string(kind) + " with fewer than two stops is not a ramp");
  }
  return false;
}

std::vector<CT_GouraudPoint> read_gouraud_points(const Ctx& ctx, pugi::xml_node shd) {
  std::vector<CT_GouraudPoint> points;
  const std::vector<pugi::xml_node> nodes = children(ctx, shd, "Point");
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    const Ctx point_ctx = child_ctx(ctx, "Point", index + 1);
    CT_GouraudPoint point;
    point.x = attr_real(point_ctx, nodes[index], "X").value_or(0.0f);
    point.y = attr_real(point_ctx, nodes[index], "Y").value_or(0.0f);
    point.edge_flag = attr_int(point_ctx, nodes[index], "EdgeFlag").value_or(0);
    if (const pugi::xml_node color = child(point_ctx, nodes[index], "Color")) {
      point.color = read_color(child_ctx(point_ctx, "Color"), color);
    }
    points.push_back(point);
  }
  return points;
}

}  // namespace

CT_Color read_color(const Ctx& ctx, pugi::xml_node element) {
  CT_Color color;
  if (const std::optional<std::vector<float>> value = attr_array(ctx, element, "Value")) {
    color.value = *value;
  }
  color.index = attr_int(ctx, element, "Index");
  color.color_space = attr_string(ctx, element, "ColorSpace");
  color.alpha = read_alpha(ctx, element, color.alpha);

  if (const pugi::xml_node axial = child(ctx, element, "AxialShd")) {
    const Ctx axial_ctx = child_ctx(ctx, "AxialShd");
    CT_AxialShd shd;
    const std::optional<Pos> start = attr_pos(axial_ctx, axial, "StartPoint");
    const std::optional<Pos> end = attr_pos(axial_ctx, axial, "EndPoint");
    if (!start || !end) {
      if (ctx.diagnostics != nullptr) {
        ctx.diagnostics->add(Diagnostic::Severity::Warning, axial_ctx.path,
                             "a gradient needs its StartPoint and EndPoint");
      }
    } else {
      shd.start_point = *start;
      shd.end_point = *end;
      shd.map_type = read_enum<MapType>(axial_ctx, axial, "MapType", "Direct, Repeat, Reflect", map_type_of)
                         .value_or(MapType::Direct);
      shd.map_unit = attr_real(axial_ctx, axial, "MapUnit");
      shd.extend = read_extend(axial_ctx, axial, 0);
      shd.stops = read_gradient_stops(axial_ctx, axial);
      if (needs_two_stops(ctx, shd.stops, "AxialShd")) {
        color.axial = std::move(shd);
      }
    }
  }

  if (const pugi::xml_node radial = child(ctx, element, "RadialShd")) {
    const Ctx radial_ctx = child_ctx(ctx, "RadialShd");
    CT_RadialShd shd;
    const std::optional<Pos> start = attr_pos(radial_ctx, radial, "StartPoint");
    const std::optional<Pos> end = attr_pos(radial_ctx, radial, "EndPoint");
    if (!start || !end) {
      if (ctx.diagnostics != nullptr) {
        ctx.diagnostics->add(Diagnostic::Severity::Warning, radial_ctx.path,
                             "a radial gradient needs its StartPoint and EndPoint");
      }
    } else {
      shd.start_point = *start;
      shd.end_point = *end;
      shd.start_radius = attr_real(radial_ctx, radial, "StartRadius").value_or(0.0f);
      shd.end_radius = attr_real(radial_ctx, radial, "EndRadius").value_or(0.0f);
      shd.eccentricity = attr_real(radial_ctx, radial, "Eccentricity").value_or(0.0f);
      shd.angle = attr_real(radial_ctx, radial, "Angle").value_or(0.0f);
      shd.map_type = read_enum<MapType>(radial_ctx, radial, "MapType", "Direct, Repeat, Reflect", map_type_of)
                         .value_or(MapType::Direct);
      shd.map_unit = attr_real(radial_ctx, radial, "MapUnit");
      shd.extend = read_extend(radial_ctx, radial, 0);
      shd.stops = read_gradient_stops(radial_ctx, radial);
      if (needs_two_stops(ctx, shd.stops, "RadialShd")) {
        color.radial = std::move(shd);
      }
    }
  }

  if (const pugi::xml_node gouraud = child(ctx, element, "GouraudShd")) {
    const Ctx gouraud_ctx = child_ctx(ctx, "GouraudShd");
    CT_GouraudShd shd;
    shd.points = read_gouraud_points(gouraud_ctx, gouraud);
    shd.back_color = read_back_color(gouraud_ctx, gouraud);
    if (const std::optional<int> extend = attr_int(gouraud_ctx, gouraud, "Extend")) {
      shd.extend = *extend;
    }
    // Three points are the standard's minimum (表 31); fewer is a broken triangle.
    if (shd.points.size() >= 3) {
      color.gouraud = std::move(shd);
    } else if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Warning, gouraud_ctx.path,
                           "a GouraudShd needs at least three points");
    }
  }

  if (const pugi::xml_node la_gouraud = child(ctx, element, "LaGourandShd")) {
    const Ctx la_ctx = child_ctx(ctx, "LaGourandShd");
    CT_LaGouraudShd shd;
    shd.points = read_gouraud_points(la_ctx, la_gouraud);
    shd.back_color = read_back_color(la_ctx, la_gouraud);
    shd.vertices_per_row = attr_int(la_ctx, la_gouraud, "VerticesPerRow").value_or(0);
    if (const std::optional<int> extend = attr_int(la_ctx, la_gouraud, "Extend")) {
      shd.extend = *extend;
    }
    if (shd.points.size() >= 4) {
      color.la_gouraud = std::move(shd);
    } else if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Warning, la_ctx.path,
                           "a LaGourandShd needs at least four points");
    }
  }

  return color;
}

std::optional<CT_Color> read_color_child(const Ctx& ctx, pugi::xml_node parent,
                                         std::string_view local) {
  // The attribute spelling first, as this parser has always read it: some generators write the
  // colour as `FillColor="156 82 35"` and never write the element.
  if (const std::optional<std::string_view> text = raw_attr(ctx, parent, local)) {
    if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Legacy,
                           ctx.path + "@" + std::string(local),
                           "the standard writes this colour as an element, not an attribute");
    }
    CT_Color color;
    color.value = parse_array_text(ctx, ctx.path + "@" + std::string(local), *text);
    return color;
  }
  const pugi::xml_node element = child(ctx, parent, local);
  if (!element) {
    return std::nullopt;
  }
  return read_color(child_ctx(ctx, local), element);
}

CT_GraphicUnit read_graphic_unit(const Ctx& ctx, pugi::xml_node node) {
  CT_GraphicUnit unit;
  if (const std::optional<BBox> boundary = attr_box(ctx, node, "Boundary")) {
    unit.boundary = *boundary;
  }
  unit.name = attr_string(ctx, node, "Name");
  if (const std::optional<bool> visible = attr_bool(ctx, node, "Visible")) {
    unit.visible = *visible;
  }
  unit.ctm = attr_matrix(ctx, node, "CTM");
  // `DrawParam` is the schema's spelling; `DrawParamID` is what several generators write.
  if (std::optional<std::string> draw_param = attr_string(ctx, node, "DrawParam")) {
    unit.draw_param = std::move(draw_param);
  } else if (std::optional<std::string> legacy = attr_string(ctx, node, "DrawParamID")) {
    if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Legacy, ctx.path + "@DrawParamID",
                           "the standard names this attribute DrawParam");
    }
    unit.draw_param = std::move(legacy);
  }
  unit.line_width = attr_real(ctx, node, "LineWidth");
  unit.cap =
      read_enum<CapStyle>(ctx, node, "Cap", "Butt, Round, Square", cap_of);
  unit.join =
      read_enum<JoinStyle>(ctx, node, "Join", "Miter, Round, Bevel", join_of);
  unit.miter_limit = attr_real(ctx, node, "MiterLimit");
  unit.dash_offset = attr_real(ctx, node, "DashOffset");
  unit.dash_pattern = attr_array(ctx, node, "DashPattern");
  unit.alpha = read_alpha(ctx, node, unit.alpha);
  return unit;
}

}  // namespace ofd::schema
