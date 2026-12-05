#include "ofd/schema/page.hpp"

#include "ofd/numbers.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ofd::schema {
namespace {

int hex_value(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

// One `#`-prefixed component: `#ee` and `#e` are both an 8-bit channel, the two-digit meaning
// repeated (`#e` is 0xee), because that is how a generator writes a whole palette.
bool parse_hex_component(std::string_view token, float& out) {
  if (token.size() < 2 || token.size() > 3 || token.front() != '#') {
    return false;
  }
  int value = 0;
  for (std::size_t index = 1; index < token.size(); ++index) {
    const int digit = hex_value(token[index]);
    if (digit < 0) {
      return false;
    }
    value = value * 16 + digit;
  }
  out = static_cast<float>(token.size() == 2 ? value * 17 : value);
  return true;
}

// `#RRGGBB` and `#RGB`, the whole colour in one token: expanded here into the three 8-bit
// components it means.
bool parse_whole_hex(std::string_view token, std::vector<float>& out) {
  if (token.size() != 7 && token.size() != 4) {
    return false;
  }
  const bool doubled = token.size() == 7;
  std::size_t index = 1;
  for (int channel = 0; channel < 3; ++channel) {
    int value = 0;
    for (int digit = 0; digit < (doubled ? 2 : 1); ++digit) {
      const int nibble = hex_value(token[index++]);
      if (nibble < 0) {
        return false;
      }
      value = value * 16 + nibble;
    }
    out.push_back(static_cast<float>(doubled ? value : value * 17));
  }
  return true;
}

// The tokens of a `Value` attribute, spaces or commas.
void split_tokens(std::string_view text, std::vector<std::string_view>& tokens) {
  tokens.clear();
  std::size_t index = 0;
  while (index < text.size()) {
    while (index < text.size() && (numbers::is_space(text[index]) || text[index] == ',')) {
      ++index;
    }
    if (index >= text.size()) {
      break;
    }
    std::size_t end = index;
    while (end < text.size() && !numbers::is_space(text[end]) && text[end] != ',') {
      ++end;
    }
    tokens.push_back(text.substr(index, end - index));
    index = end;
  }
}

// A `Value` as `CT_Color` writes it: a whole colour in hex, or a component list whose components
// may each be hex. The scale is not decided here -- the colour space and the spellings carry it --
// so the components are kept as written, with the two flags that say how they were spelled.
void read_value_text(const Ctx& ctx, std::string_view path, std::string_view text,
                     ColorValue& out) {
  std::vector<std::string_view> tokens;
  split_tokens(text, tokens);
  if (tokens.empty()) {
    return;
  }
  if (tokens.size() == 1) {
    std::vector<float> whole;
    if (parse_whole_hex(tokens[0], whole)) {
      out.value = std::move(whole);
      out.value_whole_hex = true;
      return;
    }
  }
  std::vector<float> values;
  bool hexed = false;
  for (const std::string_view token : tokens) {
    float value = 0.0f;
    if (token.front() == '#') {
      if (!parse_hex_component(token, value)) {
        if (ctx.diagnostics != nullptr) {
          ctx.diagnostics->add(Diagnostic::Severity::Warning, std::string(path),
                               "\"" + std::string(text) + "\" is not a colour");
        }
        out.value.reset();
        out.value_hexed = false;
        out.value_unreadable = true;
        return;
      }
      hexed = true;
    } else if (!parse_real(token, value)) {
      if (ctx.diagnostics != nullptr) {
        ctx.diagnostics->add(Diagnostic::Severity::Warning, std::string(path),
                             "\"" + std::string(text) + "\" is not a colour");
      }
      out.value.reset();
      out.value_hexed = false;
      out.value_unreadable = true;
      return;
    }
    values.push_back(value);
  }
  out.value = std::move(values);
  out.value_hexed = hexed;
}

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

// `Extend` is 0..3 in a gradient (表 29). An unknown value is "not written", so the resolver's
// own default answers.
std::optional<int> read_extend(const Ctx& ctx, pugi::xml_node node) {
  const std::optional<int> extend = attr_int(ctx, node, "Extend");
  if (!extend) {
    return std::nullopt;
  }
  if (*extend < 0 || *extend > 3) {
    if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@Extend",
                           "extend " + std::to_string(*extend) + " is outside 0..3");
    }
    return std::nullopt;
  }
  return extend;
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

// Defined below, with the pattern parser it needs; declared here because a colour may carry one.
void read_color_pattern(const Ctx& ctx, pugi::xml_node color_node, CT_Color& color);

CT_Color read_color(const Ctx& ctx, pugi::xml_node element) {
  CT_Color color;
  if (const std::optional<std::string> value = attr_string(ctx, element, "Value")) {
    read_value_text(ctx, ctx.path + "@Value", *value, color);
  }
  color.index = attr_int(ctx, element, "Index");
  color.color_space = attr_string(ctx, element, "ColorSpace");
  color.alpha = read_alpha(ctx, element, color.alpha);
  read_color_pattern(ctx, element, color);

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
      shd.extend = read_extend(axial_ctx, axial);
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
      shd.extend = read_extend(radial_ctx, radial);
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
    read_value_text(ctx, ctx.path + "@" + std::string(local), *text, color);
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

// Defined below, but a clip's `Text` area needs it: the text parser is shared by an object and an
// area.
CT_Text read_ct_text(const Ctx& ctx, pugi::xml_node node);

namespace {

// How deep a page block or composite may nest. pugixml's own parser has no depth limit, so a walk
// that recursed once per wrapper would be the one thing a hostile document could make expensive;
// 64 is far past any page a generator writes.
constexpr int kMaxContainerDepth = 64;

bool before_limit(const Ctx& ctx, int depth) {
  if (depth < kMaxContainerDepth) {
    return true;
  }
  if (ctx.diagnostics != nullptr) {
    ctx.diagnostics->add(Diagnostic::Severity::Error, ctx.path,
                         "containers nest deeper than 64 levels; the rest is not read");
  }
  return false;
}

std::optional<LayerType> layer_type_of(std::string_view text) {
  if (text == "Body") {
    return LayerType::Body;
  }
  if (text == "Background") {
    return LayerType::Background;
  }
  if (text == "Foreground") {
    return LayerType::Foreground;
  }
  if (text == "Custom") {
    return LayerType::Custom;
  }
  return std::nullopt;
}

std::optional<FillRule> fill_rule_of(std::string_view text) {
  if (text == "NonZero") {
    return FillRule::NonZero;
  }
  // The schema spells it "Even-Odd"; generators write "EvenOdd".
  if (text == "Even-Odd") {
    return FillRule::EvenOdd;
  }
  return std::nullopt;
}

std::optional<ReflectMethod> reflect_method_of(std::string_view text) {
  if (text == "Normal") {
    return ReflectMethod::Normal;
  }
  if (text == "Row") {
    return ReflectMethod::Row;
  }
  if (text == "Column") {
    return ReflectMethod::Column;
  }
  if (text == "RowAndColumn") {
    return ReflectMethod::RowAndColumn;
  }
  return std::nullopt;
}

std::optional<RelativeTo> relative_to_of(std::string_view text) {
  if (text == "Page") {
    return RelativeTo::Page;
  }
  if (text == "Object") {
    return RelativeTo::Object;
  }
  return std::nullopt;
}

// A `Glyphs` list: whitespace- or comma-separated glyph indices. One token that is not an index
// makes the whole list unusable, because a short list would shift every later glyph onto the wrong
// character.
bool read_glyphs(const Ctx& ctx, pugi::xml_node node, std::vector<std::uint16_t>& out) {
  const std::string text = element_text(ctx, node);
  std::size_t index = 0;
  while (index < text.size()) {
    while (index < text.size() &&
           (numbers::is_space(text[index]) || text[index] == ',')) {
      ++index;
    }
    if (index >= text.size()) {
      break;
    }
    std::size_t end = index;
    while (end < text.size() && !numbers::is_space(text[end]) && text[end] != ',') {
      ++end;
    }
    int value = 0;
    if (!parse_int(std::string_view(text).substr(index, end - index), value) || value < 0 ||
        value > 0xFFFF) {
      if (ctx.diagnostics != nullptr) {
        ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path,
                             "the glyph list is not a list of glyph indices; the entry is dropped");
      }
      return false;
    }
    out.push_back(static_cast<std::uint16_t>(value));
    index = end;
  }
  return !out.empty();
}

// CT_CGTransform (表 48).
std::optional<CT_CGTransform> read_transform(const Ctx& ctx, pugi::xml_node node) {
  CT_CGTransform transform;
  const std::optional<int> position = require_int(ctx, node, "CodePosition");
  if (!position || *position < 0) {
    return std::nullopt;
  }
  transform.code_position = *position;
  if (const std::optional<int> count = attr_int(ctx, node, "CodeCount")) {
    if (*count <= 0) {
      if (ctx.diagnostics != nullptr) {
        ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@CodeCount",
                             "a transform's character count must be at least 1");
      }
      return std::nullopt;
    }
    transform.code_count = *count;
  }
  for (const pugi::xml_node glyphs : children(ctx, node, "Glyphs")) {
    if (!read_glyphs(child_ctx(ctx, "Glyphs"), glyphs, transform.glyphs)) {
      return std::nullopt;
    }
  }
  if (transform.glyphs.empty()) {
    if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path,
                           "a CGTransform without Glyphs is dropped");
    }
    return std::nullopt;
  }
  if (const std::optional<int> glyph_count = attr_int(ctx, node, "GlyphCount")) {
    if (*glyph_count > 0 && *glyph_count != static_cast<int>(transform.glyphs.size())) {
      if (ctx.diagnostics != nullptr) {
        ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@GlyphCount",
                             "GlyphCount disagrees with the glyph list; the entry is dropped");
      }
      return std::nullopt;
    }
    if (*glyph_count > 0) {
      transform.glyph_count = *glyph_count;
    }
  } else {
    transform.glyph_count = static_cast<int>(transform.glyphs.size());
  }
  return transform;
}

// The most advances one DeltaX/DeltaY may expand to. The run-length form turns a short attribute
// into an arbitrarily long list, so the cap is what keeps a hostile document from asking for all
// the memory it likes with three tokens.
constexpr std::size_t kMaxDeltaEntries = 100000;

// `DeltaX` and `DeltaY` accept the run-length form as well as bare numbers: `g <count> <value>`
// emits `value` `count` times. A real e-invoice sets a whole row of a password block with
// `g 27 0 4.5`, so reading the attribute as a plain list would leave the code with no advances.
// A malformed group drops the list, exactly as one non-numeric entry does: a list missing its
// middle would shift every glyph after the hole.
std::optional<std::vector<float>> read_delta(const Ctx& ctx, pugi::xml_node node,
                                             std::string_view name) {
  const std::optional<std::string> text = attr_string(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  std::vector<std::string_view> tokens;
  split_tokens(*text, tokens);
  std::vector<float> values;
  for (std::size_t index = 0; index < tokens.size();) {
    if (tokens[index] == "g") {
      int count = 0;
      float value = 0.0f;
      if (index + 2 >= tokens.size() || !parse_int(tokens[index + 1], count) || count < 0 ||
          !parse_real(tokens[index + 2], value) ||
          static_cast<std::size_t>(count) > kMaxDeltaEntries - values.size()) {
        if (ctx.diagnostics != nullptr) {
          ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@" + std::string(name),
                               "a malformed run-length group is not a list of advances");
        }
        return std::nullopt;
      }
      values.insert(values.end(), static_cast<std::size_t>(count), value);
      index += 3;
      continue;
    }
    float value = 0.0f;
    if (!parse_real(tokens[index], value) || values.size() >= kMaxDeltaEntries) {
      if (ctx.diagnostics != nullptr) {
        ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@" + std::string(name),
                             "a malformed list is not a list of advances");
      }
      return std::nullopt;
    }
    values.push_back(value);
    ++index;
  }
  return values;
}

// One `ofd:TextCode` (表 46). The text is kept exactly as written: a run " AI " uses its spaces,
// and its DeltaX has an advance for every one of them.
CT_TextCode read_text_code(const Ctx& ctx, pugi::xml_node node) {
  CT_TextCode code;
  code.text = element_text_exact(ctx, node);
  code.x = attr_real(ctx, node, "X");
  code.y = attr_real(ctx, node, "Y");
  code.delta_x = read_delta(ctx, node, "DeltaX");
  code.delta_y = read_delta(ctx, node, "DeltaY");
  return code;
}

}  // namespace

// CT_Dest (表 54).
CT_Dest read_dest(const Ctx& ctx, pugi::xml_node node) {
  CT_Dest dest;
  dest.type = attr_string(ctx, node, "Type");
  dest.page_id = attr_string(ctx, node, "PageID");
  dest.left = attr_real(ctx, node, "Left");
  dest.top = attr_real(ctx, node, "Top");
  dest.right = attr_real(ctx, node, "Right");
  dest.bottom = attr_real(ctx, node, "Bottom");
  dest.zoom = attr_real(ctx, node, "Zoom");
  return dest;
}

// CT_Region: one closed subpath per `Area`, its segments in document order.
CT_Region read_region(const Ctx& ctx, pugi::xml_node node) {
  CT_Region region;
  const std::vector<pugi::xml_node> areas = children(ctx, node, "Area");
  for (std::size_t index = 0; index < areas.size(); ++index) {
    const Ctx area_ctx = child_ctx(ctx, "Area", index + 1);
    CT_Region::Area area;
    area.start = attr_pos(area_ctx, areas[index], "Start").value_or(Pos{});
    for (pugi::xml_node segment = areas[index].first_child(); segment;
         segment = segment.next_sibling()) {
      if (!is_ofd_element(segment, xml::local_name(segment))) {
        continue;
      }
      const std::string_view local = xml::local_name(segment);
      RegionSegment parsed;
      if (local == "Move") {
        parsed.kind = RegionSegment::Kind::Move;
      } else if (local == "Line") {
        parsed.kind = RegionSegment::Kind::Line;
      } else if (local == "QuadraticBezier") {
        parsed.kind = RegionSegment::Kind::QuadraticBezier;
      } else if (local == "CubicBezier") {
        parsed.kind = RegionSegment::Kind::CubicBezier;
      } else if (local == "Arc") {
        parsed.kind = RegionSegment::Kind::Arc;
      } else if (local == "Close") {
        parsed.kind = RegionSegment::Kind::Close;
        area.segments.push_back(parsed);
        continue;
      } else {
        continue;
      }
      const Ctx segment_ctx = child_ctx(area_ctx, local);
      parsed.point1 = attr_pos(segment_ctx, segment, "Point1").value_or(Pos{});
      parsed.point2 = attr_pos(segment_ctx, segment, "Point2").value_or(Pos{});
      parsed.point3 = attr_pos(segment_ctx, segment, "Point3").value_or(Pos{});
      parsed.sweep_direction = attr_bool(segment_ctx, segment, "SweepDirection").value_or(false);
      parsed.large_arc = attr_bool(segment_ctx, segment, "LargeArc").value_or(false);
      parsed.rotation_angle = attr_real(segment_ctx, segment, "RotationAngle").value_or(0.0f);
      parsed.ellipse_size = attr_array(segment_ctx, segment, "EllipseSize");
      parsed.end_point = attr_pos(segment_ctx, segment, "EndPoint");
      area.segments.push_back(parsed);
    }
    region.areas.push_back(std::move(area));
  }
  return region;
}

// CT_Action (表 51-58). The choice's element decides `kind`; the other fields follow it.
CT_Action read_action(const Ctx& ctx, pugi::xml_node node) {
  CT_Action action;
  action.event = attr_string(ctx, node, "Event").value_or("");
  if (const pugi::xml_node region = child(ctx, node, "Region")) {
    action.region = read_region(child_ctx(ctx, "Region"), region);
  }
  if (const pugi::xml_node goto_node = child(ctx, node, "Goto")) {
    const Ctx goto_ctx = child_ctx(ctx, "Goto");
    if (const pugi::xml_node dest = child(goto_ctx, goto_node, "Dest")) {
      action.kind = CT_Action::Kind::GotoDest;
      action.dest = read_dest(child_ctx(goto_ctx, "Dest"), dest);
    } else if (const pugi::xml_node bookmark = child(goto_ctx, goto_node, "Bookmark")) {
      action.kind = CT_Action::Kind::GotoBookmark;
      action.bookmark = attr_string(goto_ctx, bookmark, "Name").value_or("");
    }
  } else if (const pugi::xml_node uri = child(ctx, node, "URI")) {
    action.kind = CT_Action::Kind::Uri;
    action.uri = attr_string(ctx, uri, "URI");
    action.base = attr_string(ctx, uri, "Base");
    action.target = attr_string(ctx, uri, "Target");
  } else if (const pugi::xml_node goto_a = child(ctx, node, "GotoA")) {
    action.kind = CT_Action::Kind::GotoA;
    action.attach_id = attr_string(ctx, goto_a, "AttachID");
    action.new_window = attr_bool(ctx, goto_a, "NewWindow");
  } else if (const pugi::xml_node sound = child(ctx, node, "Sound")) {
    action.kind = CT_Action::Kind::Sound;
    action.resource_id = attr_string(ctx, sound, "ResourceID");
    action.volume = attr_int(ctx, sound, "Volume");
    action.repeat = attr_bool(ctx, sound, "Repeat");
    action.synchronous = attr_bool(ctx, sound, "Synchronous");
  } else if (const pugi::xml_node movie = child(ctx, node, "Movie")) {
    action.kind = CT_Action::Kind::Movie;
    action.resource_id = attr_string(ctx, movie, "ResourceID");
    action.movie_operator = attr_string(ctx, movie, "Operator");
  }
  return action;
}

namespace {

void read_actions(const Ctx& ctx, pugi::xml_node parent, std::vector<CT_Action>& out) {
  const pugi::xml_node actions = child(ctx, parent, "Actions");
  if (!actions) {
    return;
  }
  const Ctx actions_ctx = child_ctx(ctx, "Actions");
  const std::vector<pugi::xml_node> nodes = children(actions_ctx, actions, "Action");
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    out.push_back(read_action(child_ctx(actions_ctx, "Action", index + 1), nodes[index]));
  }
}

CT_Clip read_clip(const Ctx& ctx, pugi::xml_node node) {
  CT_Clip clip;
  const std::vector<pugi::xml_node> areas = children(ctx, node, "Area");
  for (std::size_t index = 0; index < areas.size(); ++index) {
    const Ctx area_ctx = child_ctx(ctx, "Area", index + 1);
    ClipArea area;
    area.draw_param = attr_string(area_ctx, areas[index], "DrawParam");
    area.ctm = attr_matrix(area_ctx, areas[index], "CTM");
    if (const pugi::xml_node path_object = child(area_ctx, areas[index], "PathObject")) {
      // What documents carry; the schema spells it Path.
      if (ctx.diagnostics != nullptr) {
        ctx.diagnostics->add(Diagnostic::Severity::Legacy, area_ctx.path,
                             "the schema names a clip's path Path, not PathObject");
      }
      area.content = read_path_object(child_ctx(area_ctx, "PathObject"), path_object);
    } else if (const pugi::xml_node path = child(area_ctx, areas[index], "Path")) {
      area.content = read_path_object(child_ctx(area_ctx, "Path"), path);
    } else if (const pugi::xml_node text = child(area_ctx, areas[index], "Text")) {
      area.content = read_ct_text(child_ctx(area_ctx, "Text"), text);
    } else if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Warning, area_ctx.path,
                           "a clip area holds no path or text");
    }
    clip.areas.push_back(std::move(area));
  }
  return clip;
}

void read_clips(const Ctx& ctx, pugi::xml_node parent, std::vector<CT_Clip>& out) {
  const pugi::xml_node clips = child(ctx, parent, "Clips");
  if (!clips) {
    return;
  }
  const Ctx clips_ctx = child_ctx(ctx, "Clips");
  const std::vector<pugi::xml_node> nodes = children(clips_ctx, clips, "Clip");
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    out.push_back(read_clip(child_ctx(clips_ctx, "Clip", index + 1), nodes[index]));
  }
}

// CT_Image (表 43).
Border read_border(const Ctx& ctx, pugi::xml_node node) {
  Border border;
  border.line_width = attr_real(ctx, node, "LineWidth").value_or(border.line_width);
  border.horizonal_corner_radius =
      attr_real(ctx, node, "HorizonalCornerRadius").value_or(0.0f);
  border.vertical_corner_radius = attr_real(ctx, node, "VerticalCornerRadius").value_or(0.0f);
  border.dash_offset = attr_real(ctx, node, "DashOffset").value_or(0.0f);
  border.dash_pattern = attr_array(ctx, node, "DashPattern");
  border.color = read_color_child(ctx, node, "BorderColor");
  return border;
}

}  // namespace

CT_Text read_ct_text(const Ctx& ctx, pugi::xml_node node) {
  CT_Text text;
  static_cast<CT_GraphicUnit&>(text) = read_graphic_unit(ctx, node);
  text.font = require_string(ctx, node, "Font");
  if (const std::optional<float> size = require_real(ctx, node, "Size")) {
    text.size = *size;
  }
  text.stroke = attr_bool(ctx, node, "Stroke");
  text.fill = attr_bool(ctx, node, "Fill");
  if (const std::optional<float> hscale = attr_real(ctx, node, "HScale")) {
    text.hscale = *hscale;
  }
  if (const std::optional<int> direction = attr_int(ctx, node, "ReadDirection")) {
    text.read_direction = *direction;
  }
  if (const std::optional<int> direction = attr_int(ctx, node, "CharDirection")) {
    text.char_direction = *direction;
  }
  if (const std::optional<int> weight = attr_int(ctx, node, "Weight")) {
    text.weight = *weight;
  }
  if (const std::optional<bool> italic = attr_bool(ctx, node, "Italic")) {
    text.italic = *italic;
  }
  read_actions(ctx, node, text.actions);
  read_clips(ctx, node, text.clips);
  // 表 45 writes the two colours as elements, and generators write them as attributes
  // (`FillColor="156 82 35"`); `Color` is a third spelling for the fill.
  text.fill_color = read_color_child(ctx, node, "FillColor");
  if (!text.fill_color) {
    text.fill_color = read_color_child(ctx, node, "Color");
  }
  text.stroke_color = read_color_child(ctx, node, "StrokeColor");

  // The schema groups each TextCode's CGTransform entries immediately before that code, so the
  // transforms read so far belong to the code that follows them.
  std::vector<CT_CGTransform> pending;
  for (pugi::xml_node child_node = node.first_child(); child_node;
       child_node = child_node.next_sibling()) {
    if (!is_ofd_element(child_node, xml::local_name(child_node))) {
      continue;
    }
    const std::string_view local = xml::local_name(child_node);
    const Ctx child_context = child_ctx(ctx, local);
    if (local == "FillColor" || local == "StrokeColor" || local == "Color") {
      // Read above, attribute spellings included.
      continue;
    }
    if (local == "CGTransform") {
      if (std::optional<CT_CGTransform> transform =
              read_transform(child_context, child_node)) {
        pending.push_back(std::move(*transform));
      }
    } else if (local == "TextCode") {
      for (CT_CGTransform& transform : pending) {
        transform.code_index = static_cast<int>(text.codes.size());
        text.transforms.push_back(std::move(transform));
      }
      pending.clear();
      text.codes.push_back(read_text_code(child_context, child_node));
    }
  }
  return text;
}

TextObject read_text_object(const Ctx& ctx, pugi::xml_node node) {
  TextObject object;
  static_cast<CT_Text&>(object) = read_ct_text(ctx, node);
  object.id = attr_string(ctx, node, "ID");
  object.has_boundary = raw_attr(ctx, node, "Boundary").has_value();
  return object;
}

PathObject read_path_object(const Ctx& ctx, pugi::xml_node node) {
  PathObject object;
  static_cast<CT_GraphicUnit&>(object) = read_graphic_unit(ctx, node);
  object.stroke = attr_bool(ctx, node, "Stroke");
  object.fill = attr_bool(ctx, node, "Fill");
  if (const std::optional<std::string> rule = attr_string(ctx, node, "Rule")) {
    if (*rule == "Even-Odd") {
      object.rule = FillRule::EvenOdd;
    } else if (*rule == "NonZero") {
      object.rule = FillRule::NonZero;
    } else if (*rule == "EvenOdd") {
      // Close enough to the schema's "Even-Odd" that user generators write it this way.
      if (ctx.diagnostics != nullptr) {
        ctx.diagnostics->add(Diagnostic::Severity::Legacy, ctx.path + "@Rule",
                             "the schema spells this rule Even-Odd");
      }
      object.rule = FillRule::EvenOdd;
    } else if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@Rule",
                           "\"" + *rule + "\" is not a fill rule");
    }
  }
  object.stroke_color = read_color_child(ctx, node, "StrokeColor");
  object.fill_color = read_color_child(ctx, node, "FillColor");
  // A path carrying both spellings keeps the `Data` attribute, which is what this parser always
  // did and what documents that write both mean.
  if (const std::optional<std::string> attribute_data = attr_string(ctx, node, "Data")) {
    if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Legacy, ctx.path + "@Data",
                           "the standard writes the outline as an AbbreviatedData element");
    }
    object.abbreviated_data = *attribute_data;
  } else if (const pugi::xml_node data = child(ctx, node, "AbbreviatedData")) {
    object.abbreviated_data = element_text(child_ctx(ctx, "AbbreviatedData"), data);
  }
  read_actions(ctx, node, object.actions);
  read_clips(ctx, node, object.clips);
  object.id = attr_string(ctx, node, "ID");
  object.has_boundary = raw_attr(ctx, node, "Boundary").has_value();
  return object;
}

ImageObject read_image_object(const Ctx& ctx, pugi::xml_node node) {
  ImageObject object;
  static_cast<CT_GraphicUnit&>(object) = read_graphic_unit(ctx, node);
  object.resource_id = require_string(ctx, node, "ResourceID");
  object.substitution = attr_string(ctx, node, "Substitution");
  object.image_mask = attr_string(ctx, node, "ImageMask");
  if (const pugi::xml_node border = child(ctx, node, "Border")) {
    object.border = read_border(child_ctx(ctx, "Border"), border);
  }
  read_actions(ctx, node, object.actions);
  read_clips(ctx, node, object.clips);
  object.id = attr_string(ctx, node, "ID");
  object.has_boundary = raw_attr(ctx, node, "Boundary").has_value();
  return object;
}

namespace {

// CT_Pattern (8.3.3). CellContent is a page block of its own.
std::shared_ptr<CT_Pattern> read_pattern(const Ctx& ctx, pugi::xml_node node) {
  auto pattern = std::make_shared<CT_Pattern>();
  pattern->width = require_real(ctx, node, "Width").value_or(0.0f);
  pattern->height = require_real(ctx, node, "Height").value_or(0.0f);
  pattern->x_step = attr_real(ctx, node, "XStep");
  pattern->y_step = attr_real(ctx, node, "YStep");
  if (const std::optional<ReflectMethod> reflect = read_enum<ReflectMethod>(
          ctx, node, "ReflectMethod", "Normal, Row, Column, RowAndColumn", reflect_method_of)) {
    pattern->reflect_method = *reflect;
  }
  if (const std::optional<RelativeTo> relative = read_enum<RelativeTo>(
          ctx, node, "RelativeTo", "Page, Object", relative_to_of)) {
    pattern->relative_to = *relative;
  }
  pattern->ctm = attr_matrix(ctx, node, "CTM");
  pattern->thumbnail = attr_string(ctx, node, "Thumbnail");
  pattern->cell_content = std::make_shared<CT_PageBlock>();
  if (const pugi::xml_node cell = child(ctx, node, "CellContent")) {
    read_page_objects(child_ctx(ctx, "CellContent"), cell, pattern->cell_content->objects, 0);
  }
  return pattern;
}

}  // namespace

// The pattern a colour names is read here rather than in read_color, because it needs the page
// block's parser; a colour with a Pattern child keeps the pattern and its own solid fallback.
void read_color_pattern(const Ctx& ctx, pugi::xml_node color_node, CT_Color& color) {
  if (const pugi::xml_node pattern = child(ctx, color_node, "Pattern")) {
    color.pattern = read_pattern(child_ctx(ctx, "Pattern"), pattern);
  }
}

namespace {

void read_objects_into(const Ctx& ctx, pugi::xml_node parent, std::vector<PageObject>& objects,
                       int depth);

}  // namespace

PageBlock read_page_block(const Ctx& ctx, pugi::xml_node node, int depth) {
  PageBlock block;
  block.id = attr_string(ctx, node, "ID");
  // CT_PageBlock carries no Boundary (表 16); a generator that writes one means it as a group clip.
  if (const std::optional<BBox> boundary = attr_box(ctx, node, "Boundary")) {
    if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Legacy, ctx.path + "@Boundary",
                           "the schema gives a PageBlock no Boundary");
    }
    block.boundary = *boundary;
  }
  if (before_limit(ctx, depth)) {
    read_objects_into(ctx, node, block.objects, depth + 1);
  }
  return block;
}

CompositeObject read_composite_object(const Ctx& ctx, pugi::xml_node node, int depth) {
  CompositeObject composite;
  static_cast<CT_GraphicUnit&>(composite) = read_graphic_unit(ctx, node);
  composite.resource_id = require_string(ctx, node, "ResourceID");
  read_actions(ctx, node, composite.actions);
  read_clips(ctx, node, composite.clips);
  composite.id = attr_string(ctx, node, "ID");
  composite.has_boundary = raw_attr(ctx, node, "Boundary").has_value();
  if (before_limit(ctx, depth)) {
    read_objects_into(ctx, node, composite.inline_objects, depth + 1);
  }
  return composite;
}

namespace {

void read_objects_into(const Ctx& ctx, pugi::xml_node parent, std::vector<PageObject>& objects,
                       int depth) {
  for (pugi::xml_node child_node = parent.first_child(); child_node;
       child_node = child_node.next_sibling()) {
    if (child_node.type() != pugi::node_element) {
      continue;
    }
    if (!xml::is_ofd_namespace(xml::ns_uri(child_node))) {
      // A foreign-namespace element is not OFD content; it is not this layer's to judge.
      continue;
    }
    const std::string_view local = xml::local_name(child_node);
    const Ctx child_context = child_ctx(ctx, local);
    if (local == "TextObject") {
      objects.emplace_back(read_text_object(child_context, child_node));
    } else if (local == "PathObject") {
      objects.emplace_back(read_path_object(child_context, child_node));
    } else if (local == "ImageObject") {
      objects.emplace_back(read_image_object(child_context, child_node));
    } else if (local == "CompositeObject") {
      objects.emplace_back(
          std::make_shared<CompositeObject>(read_composite_object(child_context, child_node, depth)));
    } else if (local == "PageBlock") {
      objects.emplace_back(
          std::make_shared<PageBlock>(read_page_block(child_context, child_node, depth)));
    } else {
      if (ctx.diagnostics != nullptr) {
        ctx.diagnostics->add(Diagnostic::Severity::Warning, child_context.path,
                             "an element this model has no object for is skipped");
      }
    }
  }
}

}  // namespace

void read_page_objects(const Ctx& ctx, pugi::xml_node parent, std::vector<PageObject>& objects,
                       int depth) {
  read_objects_into(ctx, parent, objects, depth);
}

namespace {

// CT_PageArea (表 4).
CT_PageArea read_page_area(const Ctx& ctx, pugi::xml_node node) {
  CT_PageArea area;
  const pugi::xml_node physical = child(ctx, node, "PhysicalBox");
  if (physical) {
    if (const std::optional<BBox> box = parse_box_text(
            ctx, child_ctx(ctx, "PhysicalBox").path, element_text(ctx, physical))) {
      area.physical_box = *box;
    }
  } else {
    if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Error, ctx.path,
                           "a page area needs a PhysicalBox");
    }
  }
  if (const pugi::xml_node box = child(ctx, node, "ApplicationBox")) {
    area.application_box =
        parse_box_text(ctx, child_ctx(ctx, "ApplicationBox").path, element_text(ctx, box));
  }
  if (const pugi::xml_node box = child(ctx, node, "ContentBox")) {
    area.content_box =
        parse_box_text(ctx, child_ctx(ctx, "ContentBox").path, element_text(ctx, box));
  }
  if (const pugi::xml_node box = child(ctx, node, "BleedBox")) {
    area.bleed_box = parse_box_text(ctx, child_ctx(ctx, "BleedBox").path, element_text(ctx, box));
  }
  return area;
}

// The layers of a page, in document order. The schema puts them under `Content`, and the documents
// in the wild also group them in `PageBlock`s -- which is why the walk descends through a block
// and carries its Boundary as the layer's clip.
void collect_layers(const Ctx& ctx, pugi::xml_node parent, std::optional<BBox> block_boundary,
                    Page& page, int depth) {
  for (pugi::xml_node child_node = parent.first_child(); child_node;
       child_node = child_node.next_sibling()) {
    if (child_node.type() != pugi::node_element ||
        !xml::is_ofd_namespace(xml::ns_uri(child_node))) {
      continue;
    }
    const std::string_view local = xml::local_name(child_node);
    const Ctx child_context = child_ctx(ctx, local);
    if (local == "Layer") {
      Layer layer;
      if (const std::optional<std::string> type = attr_string(child_context, child_node, "Type")) {
        if (const std::optional<LayerType> parsed =
                layer_type_of(*type)) {
          layer.type = *parsed;
        } else if (child_context.diagnostics != nullptr) {
          child_context.diagnostics->add(Diagnostic::Severity::Warning,
                                         child_context.path + "@Type",
                                         "\"" + *type + "\" is not a layer type");
        }
      }
      layer.id = attr_string(child_context, child_node, "ID");
      layer.draw_param = attr_string(child_context, child_node, "DrawParam");
      layer.block_boundary = block_boundary;
      if (before_limit(child_context, depth)) {
        read_objects_into(child_context, child_node, layer.objects, depth + 1);
      }
      page.layers.push_back(std::move(layer));
      continue;
    }
    if (local == "Actions" || local == "Area" || local == "Template" || local == "PageRes") {
      continue;
    }
    // Another container -- `Content`, a `PageBlock`, or an element from a later revision: descend.
    std::optional<BBox> boundary = block_boundary;
    if (local == "PageBlock") {
      boundary = attr_box(child_context, child_node, "Boundary");
    }
    if (before_limit(child_context, depth)) {
      collect_layers(child_context, child_node, boundary, page, depth + 1);
    }
  }
}

bool is_page_root(pugi::xml_node root) {
  return root.type() == pugi::node_element &&
         xml::is_ofd_namespace(xml::ns_uri(root)) && xml::local_name(root) == "Page";
}

}  // namespace

Page parse_page(const Ctx& ctx, pugi::xml_node root) {
  if (!is_page_root(root)) {
    throw SchemaError("ofd schema: root is not an ofd:Page element");
  }
  Page page;
  for (pugi::xml_node child_node = root.first_child(); child_node;
       child_node = child_node.next_sibling()) {
    if (child_node.type() != pugi::node_element ||
        !xml::is_ofd_namespace(xml::ns_uri(child_node))) {
      continue;
    }
    const std::string_view local = xml::local_name(child_node);
    const Ctx child_context = child_ctx(ctx, local);
    if (local == "Template") {
      PageTemplateRef reference;
      reference.template_id = require_string(child_context, child_node, "TemplateID").value_or("");
      if (reference.template_id.empty()) {
        continue;
      }
      if (const std::optional<std::string> z_order =
              attr_string(child_context, child_node, "ZOrder")) {
        if (*z_order == "Foreground") {
          reference.z_order = TemplateOrder::Foreground;
        } else if (*z_order == "Background") {
          reference.z_order = TemplateOrder::Background;
        } else if (*z_order == "Body") {
          if (child_context.diagnostics != nullptr) {
            child_context.diagnostics->add(Diagnostic::Severity::Legacy,
                                           child_context.path + "@ZOrder",
                                           "Page.xsd gives ZOrder Background and Foreground; Body "
                                           "is what a generator writes for the body slot");
          }
          reference.z_order = TemplateOrder::Body;
        } else {
          if (child_context.diagnostics != nullptr) {
            child_context.diagnostics->add(Diagnostic::Severity::Legacy,
                                           child_context.path + "@ZOrder",
                                           "\"" + *z_order + "\" is read as Background");
          }
        }
      }
      page.templates.push_back(std::move(reference));
    } else if (local == "PageRes") {
      const std::string entry = element_text(child_context, child_node);
      if (!entry.empty()) {
        page.page_res.push_back(entry);
      }
    } else if (local == "Area") {
      page.area = read_page_area(child_context, child_node);
    } else if (local == "Content") {
      collect_layers(child_context, child_node, std::nullopt, page, 0);
    } else if (local == "Actions") {
      const std::vector<pugi::xml_node> nodes = children(child_context, child_node, "Action");
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        page.actions.push_back(read_action(child_ctx(child_context, "Action", index + 1),
                                           nodes[index]));
      }
    }
  }
  return page;
}

Page parse_page(pugi::xml_node root, Diagnostics* diagnostics) {
  if (!is_page_root(root)) {
    throw SchemaError("ofd schema: root is not an ofd:Page element");
  }
  Ctx ctx;
  ctx.diagnostics = diagnostics;
  ctx.path = "Page";
  return parse_page(ctx, root);
}

}  // namespace ofd::schema
