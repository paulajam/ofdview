#include "ofd/content.hpp"

#include "ofd/numbers.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "ofd/xml.hpp"

namespace ofd {
namespace {

char ascii_lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool ascii_iequals(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t index = 0; index < a.size(); ++index) {
    if (ascii_lower(a[index]) != ascii_lower(b[index])) {
      return false;
    }
  }
  return true;
}

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Reads the whole of `text` as a number; false when it is empty or carries trailing
// characters, which is how "0.5mm" is rejected instead of read as 0.5. std::from_chars also
// accepts the "inf" and "nan" spellings, which are not numbers this layer can use: a NaN
// coordinate would survive any later clamp, so non-finite values are rejected here.
bool parse_real(std::string_view text, float& out) {
  const char* const first = text.data();
  const char* const last = first + text.size();
  if (first == last) {
    return false;
  }
  const std::from_chars_result result = std::from_chars(first, last, out);
  return result.ec == std::errc{} && result.ptr == last && std::isfinite(out);
}

bool parse_int(std::string_view text, int& out) {
  const char* const first = text.data();
  const char* const last = first + text.size();
  if (first == last) {
    return false;
  }
  const std::from_chars_result result = std::from_chars(first, last, out);
  return result.ec == std::errc{} && result.ptr == last;
}

// Whitespace-separated numbers; false -- with `out` left empty -- as soon as one token is
// not a number, so a list is either wholly usable or wholly absent.

// The most numbers one `DeltaX`/`DeltaY` may expand to. The run-length form turns a short
// attribute into an arbitrarily long list, so the cap is what keeps a hostile document from
// asking for all the memory it likes with one number.
constexpr std::size_t kMaxDeltaEntries = 100000;

// `DeltaX` and `DeltaY` accept the run-length form as well as bare numbers: `g <count>
// <value>` emits `value` `count` times, and a bare number emits once. A real e-invoice sets
// a whole row of a password block with `g 27 0 4.5`, so reading the attribute as a plain
// list would leave the whole code with no advances at all. A malformed group drops the
// list, exactly as one non-numeric entry does: a list missing its middle would shift every
// glyph after the hole.
bool parse_delta_list(std::string_view text, std::vector<float>& out) {
  out.clear();
  std::vector<std::string_view> tokens;
  std::size_t index = 0;
  while (index < text.size()) {
    if (is_space(text[index])) {
      ++index;
      continue;
    }
    std::size_t end = index;
    while (end < text.size() && !is_space(text[end])) {
      ++end;
    }
    tokens.push_back(text.substr(index, end - index));
    index = end;
  }

  for (std::size_t token = 0; token < tokens.size();) {
    if (tokens[token] == "g") {
      int count = 0;
      float value = 0.0f;
      if (token + 2 >= tokens.size() || !parse_int(tokens[token + 1], count) || count < 0 ||
          !parse_real(tokens[token + 2], value) ||
          static_cast<std::size_t>(count) > kMaxDeltaEntries - out.size()) {
        out.clear();
        return false;
      }
      out.insert(out.end(), static_cast<std::size_t>(count), value);
      token += 3;
      continue;
    }
    float value = 0.0f;
    if (!parse_real(tokens[token], value)) {
      out.clear();
      return false;
    }
    if (out.size() >= kMaxDeltaEntries) {
      out.clear();
      return false;
    }
    out.push_back(value);
    ++token;
  }
  return true;
}

// An attribute as an owned string, an absent one as empty.
std::string attr_string(pugi::xml_node n, std::string_view local) {
  return std::string(xml::attr(n, local).value_or(""));
}

// A boolean attribute as OFD writes it: "true"/"false" in any case, and 1/0, which is what
// an XML schema boolean allows. Anything else is the default.
bool attr_is_true(pugi::xml_node n, std::string_view local) {
  const std::optional<std::string_view> text = xml::attr(n, local);
  if (!text) {
    return false;
  }
  return ascii_iequals(*text, "true") || *text == "1";
}

// `Visible="false"` hides an object the document still carries. Only the explicit false
// hides it: an object that does not say, or says something this layer cannot read, stays
// visible, which is what the schema's default of true means.
bool object_is_visible(pugi::xml_node n) {
  const std::optional<std::string_view> visible = xml::attr(n, "Visible");
  if (!visible) {
    return true;
  }
  return !(ascii_iequals(*visible, "false") || *visible == "0");
}

// Reads an attribute into `out`, leaving it untouched when the attribute is absent or is
// not a single number: a value this layer cannot read never invalidates the object.
void read_real_attr(pugi::xml_node n, std::string_view local, float& out) {
  float value = 0.0f;
  const std::optional<std::string_view> text = xml::attr(n, local);
  if (text && parse_real(*text, value)) {
    out = value;
  }
}

// `Boundary` is four space-separated numbers (x y w h). A value of any other length, or one
// that is not numbers, is reported as absent so the object keeps its default placement
// instead of landing somewhere arbitrary.
std::optional<BBox> boundary_of(pugi::xml_node n) {
  const std::optional<std::string_view> text = xml::attr(n, "Boundary");
  std::vector<float> values;
  if (!text || !parse_real_list(*text, values) || values.size() != std::size_t{4}) {
    return std::nullopt;
  }
  return BBox{values[0], values[1], values[2], values[3]};
}

// `CTM` is six space-separated numbers in the OFD matrix order; a value of any other length
// reads as no transformation, which leaves the object in page coordinates.
std::optional<Matrix> ctm_of(pugi::xml_node n) {
  const std::optional<std::string_view> text = xml::attr(n, "CTM");
  std::vector<float> values;
  if (!text || !parse_real_list(*text, values) || values.size() != std::size_t{6}) {
    return std::nullopt;
  }
  return Matrix{values[0], values[1], values[2], values[3], values[4], values[5]};
}

// An object's `ofd:Clips`: one region per `ofd:Clip`, and a `Clip` whose areas this build cannot
// turn into geometry -- a text area, or a path with no data -- contributes nothing rather than
// clipping the object away. Several areas in one `Clip` are a union; the first that carries a
// path is the region used, which is what every document seen so far writes.
void read_clips(pugi::xml_node n, std::vector<ClipArea>& out) {
  const pugi::xml_node clips = xml::child(n, xml::kOfdNs, "Clips");
  if (!clips) {
    return;
  }
  for (const pugi::xml_node clip : xml::children(clips, xml::kOfdNs, "Clip")) {
    for (const pugi::xml_node area : xml::children(clip, xml::kOfdNs, "Area")) {
      const pugi::xml_node path = xml::child(area, xml::kOfdNs, "Path");
      if (!path) {
        continue;
      }
      ClipArea parsed;
      parsed.data = attr_string(path, "Data");
      if (parsed.data.empty()) {
        parsed.data = xml::text(xml::child(path, xml::kOfdNs, "AbbreviatedData"));
      }
      if (parsed.data.empty()) {
        continue;
      }
      parsed.boundary = boundary_of(path).value_or(BBox{});
      parsed.area_ctm = ctm_of(area);
      const std::optional<std::string_view> rule = xml::attr(path, "Rule");
      parsed.even_odd =
          rule && (ascii_iequals(*rule, "Even-Odd") || ascii_iequals(*rule, "EvenOdd"));
      out.push_back(std::move(parsed));
      break;
    }
  }
}

int hex_digit(char c) {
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

// `#RRGGBB`, and the `#RGB` shorthand whose digits are repeated (0xF -> 0xFF).
bool parse_hex_color(std::string_view text, Color& out) {
  if (text.size() != std::size_t{7} && text.size() != std::size_t{4}) {
    return false;
  }
  const bool doubled = text.size() == std::size_t{7};
  int channels[3] = {0, 0, 0};
  std::size_t offset = 1;
  for (int channel = 0; channel < 3; ++channel) {
    int value = 0;
    for (int digit = 0; digit < (doubled ? 2 : 1); ++digit) {
      const int nibble = hex_digit(text[offset++]);
      if (nibble < 0) {
        return false;
      }
      value = value * 16 + nibble;
    }
    channels[channel] = doubled ? value : value * 17;
  }
  out.kind = Color::Kind::Rgb;
  out.c[0] = static_cast<float>(channels[0]) / 255.0f;
  out.c[1] = static_cast<float>(channels[1]) / 255.0f;
  out.c[2] = static_cast<float>(channels[2]) / 255.0f;
  return true;
}

// One component written as hex, `#ee` or `#0`: some generators write every component that way
// instead of a decimal number, and a whole colour as `#ee #20 #25`.
bool parse_hex_component(std::string_view token, float& out) {
  if (token.size() < std::size_t{2} || token.size() > std::size_t{3} || token.front() != '#') {
    return false;
  }
  int value = 0;
  for (std::size_t index = 1; index < token.size(); ++index) {
    const int nibble = hex_digit(token[index]);
    if (nibble < 0) {
      return false;
    }
    value = value * 16 + nibble;
  }
  // `#0` is the one-digit form, repeated the way `#RGB` is: 0x0 -> 0x00, 0xF -> 0xFF.
  out = static_cast<float>(token.size() == std::size_t{2} ? value * 17 : value);
  return true;
}

// The OFD list form: one number is gray, `r g b` is RGB and `c m y k` is CMYK, one 0..1
// component per number. Each component may also be written as hex (`#ee`, `#0`), which is how
// one document writes its whole palette. The component count is what decides the model: the ColorSpace a colour
// object names is parsed into the resource tables but never consulted (see the README's known
// limitations), so a one-component colour has to be read as the gray it is rather than as an RGB
// triple with no components.
bool parse_list_color(std::string_view text, Color& out) {
  std::vector<float> values;
  // Hex components come first: `parse_real_list` would reject the '#', and they carry the
  // 8-bit scale whether or not any component is above 1.
  bool hexed = false;
  {
    std::size_t index = 0;
    while (index < text.size()) {
      while (index < text.size() && is_space(text[index])) {
        ++index;
      }
      if (index >= text.size()) {
        break;
      }
      std::size_t end = index;
      while (end < text.size() && !is_space(text[end])) {
        ++end;
      }
      const std::string_view token = text.substr(index, end - index);
      float value = 0.0f;
      if (token.front() == '#') {
        if (!parse_hex_component(token, value)) {
          return false;
        }
        hexed = true;
        values.push_back(value);
      } else {
        float number = 0.0f;
        if (hexed || !parse_real(token, number)) {
          return false;
        }
        values.push_back(number);
      }
      index = end;
    }
  }
  if (values.empty()) {
    return false;
  }
  if (values.size() == std::size_t{1}) {
    out.kind = Color::Kind::Gray;
  } else if (values.size() == std::size_t{3}) {
    out.kind = Color::Kind::Rgb;
  } else if (values.size() == std::size_t{4}) {
    out.kind = Color::Kind::Cmyk;
  } else {
    return false;
  }
  // Components above 1 are 8-bit channels, not 0..1 fractions: a real e-invoice writes
  // `156 82 35` for the brown it uses. The object's ColorSpace is deliberately not
  // consulted -- the invoice references an ID its package does not even declare -- so the
  // range of the numbers is what says which of the two spellings this is.
  const bool eight_bit = hexed || std::any_of(values.begin(), values.end(),
                                              [](float value) { return value > 1.0f; });
  for (std::size_t index = 0; index < values.size(); ++index) {
    out.c[index] = eight_bit ? std::clamp(values[index] / 255.0f, 0.0f, 1.0f) : values[index];
  }
  return true;
}

// One colour attribute value. A value that is neither hex nor a component list falls back to
// opaque black, so an unreadable colour shows up as black ink instead of dropping the object
// that carries it.
Color parse_color(std::string_view text) {
  Color color;
  // A whole colour in hex (`#RRGGBB`, `#RGB`) or a component list, whose components may each be
  // hex too (`#ee #20 #25`). The whole-colour form is tried first; the list handles the rest.
  const bool parsed = !text.empty() && text.front() == '#' && parse_hex_color(text, color)
                          ? true
                          : parse_list_color(text, color);
  return parsed ? color : Color{};
}

// The `Value` of a `FillColor`/`StrokeColor`/`Color` child element, which is how OFD writes
// a paint when the object also names its ColorSpace. A real e-invoice carries every colour
// this way, so an attribute-only reader would paint the whole page black.
//
// CT_Color's own `Alpha` is read from the same element and multiplies the object's: a
// document that writes `<ofd:StrokeColor Value="0 0 0" Alpha="0"/>` has taken that stroke
// out, and painting it would show a line its author removed.
std::optional<Paint> paint_color(pugi::xml_node n, std::string_view local);

// The two numbers of a `StartPoint`/`EndPoint`, in the object's own frame.
bool read_point(pugi::xml_node n, std::string_view local, float& x, float& y) {
  const std::optional<std::string_view> text = xml::attr(n, local);
  std::vector<float> values;
  if (!text || !parse_real_list(*text, values) || values.size() != std::size_t{2}) {
    return false;
  }
  x = values[0];
  y = values[1];
  return true;
}

// The stops of a gradient: one `ofd:Segment` per stop, each with a `Position` and a `Color`
// child. A segment whose position or colour cannot be read is dropped rather than shifting
// every stop after it, and a gradient left with fewer than two stops is not a ramp.
void read_segments(pugi::xml_node gradient_node, Gradient& out) {
  for (const pugi::xml_node segment : xml::children(gradient_node, xml::kOfdNs, "Segment")) {
    float position = 0.0f;
    const std::optional<std::string_view> at = xml::attr(segment, "Position");
    if (at && !parse_real(*at, position)) {
      continue;
    }
    const std::optional<Paint> color = paint_color(segment, "Color");
    if (!color) {
      continue;
    }
    out.stops.push_back(GradientStop{position, color->color});
  }
}

// CT_Color's gradient children. `AxialShd` is a linear ramp between two points and `RadialShd`
// a circular one between two radii; a `GouraudShd` or a `Pattern` this viewer cannot draw is
// left alone, so the colour element keeps its solid fallback instead of the whole paint
// disappearing. Everything this build cannot place exactly is a limit, not an error.
std::optional<Gradient> read_gradient(pugi::xml_node color_element) {
  for (const pugi::xml_node node : {xml::child(color_element, xml::kOfdNs, "AxialShd"),
                                    xml::child(color_element, xml::kOfdNs, "RadialShd")}) {
    if (!node) {
      continue;
    }
    Gradient gradient;
    gradient.kind = xml::local_name(node) == "RadialShd" ? Gradient::Kind::Radial
                                                        : Gradient::Kind::Axial;
    if (!read_point(node, "StartPoint", gradient.start_x, gradient.start_y) ||
        !read_point(node, "EndPoint", gradient.end_x, gradient.end_y)) {
      return std::nullopt;
    }
    int extend = 0;
    const std::optional<std::string_view> extend_attr = xml::attr(node, "Extend");
    if (extend_attr && parse_int(*extend_attr, extend) && extend >= 0 && extend <= 3) {
      gradient.extend = extend;
    }
    if (gradient.kind == Gradient::Kind::Radial) {
      read_real_attr(node, "StartRadius", gradient.start_radius);
      read_real_attr(node, "EndRadius", gradient.end_radius);
    }
    read_segments(node, gradient);
    if (gradient.stops.size() < std::size_t{2}) {
      return std::nullopt;
    }
    return gradient;
  }
  return std::nullopt;
}

std::optional<Paint> paint_color(pugi::xml_node n, std::string_view local) {
  const std::optional<std::string_view> attribute = xml::attr(n, local);
  if (attribute && !attribute->empty()) {
    return Paint{parse_color(*attribute), std::nullopt};
  }
  const pugi::xml_node element = xml::child(n, xml::kOfdNs, local);
  if (!element) {
    return std::nullopt;
  }
  if (const std::optional<Gradient> gradient = read_gradient(element)) {
    // The first stop is the paint's solid fallback: a renderer that cannot draw the ramp
    // still paints the object in the colour the gradient starts with.
    return Paint{gradient->stops.front().color, gradient};
  }
  const std::optional<std::string_view> value = xml::attr(element, "Value");
  if (!value || value->empty()) {
    return std::nullopt;
  }
  Color color = parse_color(*value);
  int alpha = 0;
  const std::optional<std::string_view> alpha_attr = xml::attr(element, "Alpha");
  if (alpha_attr && parse_int(*alpha_attr, alpha) && alpha >= 0 && alpha <= 255) {
    color.alpha *= static_cast<float>(alpha) / 255.0f;
  }
  return Paint{color, std::nullopt};
}

// A paint attribute (`StrokeColor`, `FillColor`) together with the boolean that switches it
// off. OFD writes `Fill="false"` on a path that only strokes and keeps the colour attribute
// in the file, and such a path must not be filled.
std::optional<Paint> paint_of(pugi::xml_node n, std::string_view color_attr,
                              std::string_view flag_attr) {
  std::optional<Paint> color = paint_color(n, color_attr);
  if (!color) {
    return std::nullopt;
  }
  const std::optional<std::string_view> flag = xml::attr(n, flag_attr);
  if (flag && (ascii_iequals(*flag, "false") || *flag == "0")) {
    return std::nullopt;
  }
  return color;
}

// `Cap` and `Join` name the end-cap and corner styles; this layer only distinguishes the
// round ones, which the renderer draws differently from the mitered/square default.
bool attr_is_round(pugi::xml_node n, std::string_view local) {
  const std::optional<std::string_view> text = xml::attr(n, local);
  return text && ascii_iequals(*text, "Round");
}

// The text colour: OFD writes it as `FillColor`, with `Color` as the spelling some
// generators use. Without either, text paints opaque black.
Paint text_fill(pugi::xml_node n) {
  if (const std::optional<Paint> fill = paint_color(n, "FillColor")) {
    return *fill;
  }
  if (const std::optional<Paint> color = paint_color(n, "Color")) {
    return *color;
  }
  return Paint{};
}

TextCode parse_text_code(pugi::xml_node n) {
  TextCode code;
  code.text = xml::text(n);
  read_real_attr(n, "X", code.x);
  read_real_attr(n, "Y", code.y);
  // A list with one dropped entry would shift every later glyph, so an unusable DeltaX is
  // reported as no list at all and the layout layer falls back to font metrics.
  const std::optional<std::string_view> delta = xml::attr(n, "DeltaX");
  std::vector<float> advances;
  if (delta && parse_delta_list(*delta, advances)) {
    code.delta_x_mm = std::move(advances);
  }
  // DeltaY sets the vertical advance between glyphs, so a single code can set the rows of
  // a block; an unusable list is dropped for the same reason as DeltaX.
  const std::optional<std::string_view> delta_y = xml::attr(n, "DeltaY");
  std::vector<float> rises;
  if (delta_y && parse_delta_list(*delta_y, rises)) {
    code.delta_y_mm = std::move(rises);
  }
  return code;
}

TextObject parse_text_object(pugi::xml_node n) {
  TextObject text;
  text.id = attr_string(n, "ID");
  text.font_id = attr_string(n, "Font");
  text.boundary = boundary_of(n).value_or(BBox{});
  read_real_attr(n, "Size", text.size_mm);
  text.fill = text_fill(n);
  // CT_Text's own weight and slant. 600 is where weight stops being regular, which is the
  // usual reading of the 400-700 pairs OFD generators emit.
  int weight = 0;
  const std::optional<std::string_view> weight_attr = xml::attr(n, "Weight");
  if (weight_attr && parse_int(*weight_attr, weight) && weight >= 0 && weight <= 1000) {
    text.weight = weight;
  }
  text.italic = attr_is_true(n, "Italic");
  float hscale = 0.0f;
  const std::optional<std::string_view> hscale_attr = xml::attr(n, "HScale");
  if (hscale_attr && parse_real(*hscale_attr, hscale) && hscale > 0.0f &&
      hscale <= 8.0f) {
    text.hscale = hscale;
  }
  read_clips(n, text.clips);
  int alpha = 0;
  const std::optional<std::string_view> alpha_attr = xml::attr(n, "Alpha");
  if (alpha_attr && parse_int(*alpha_attr, alpha) && alpha >= 0 && alpha <= 255) {
    text.alpha = alpha;
  }
  text.ctm = ctm_of(n);
  for (const pugi::xml_node code : xml::children(n, xml::kOfdNs, "TextCode")) {
    text.codes.push_back(parse_text_code(code));
  }
  return text;
}

// The draw parameter a path takes its stroke style from: its own `DrawParam` -- or the
// `DrawParamID` spelling some generators use -- when it carries one, and otherwise the one
// its layer declares, since CT_Layer carries the attribute too and the schema's intent is
// that a layer sets the style of the objects in it.
const DrawParamRes* path_draw_param(pugi::xml_node n, const ResourceSet& resources,
                                    const DrawParamRes* inherited) {
  for (const std::string_view spelling : {"DrawParam", "DrawParamID"}) {
    const std::string id = attr_string(n, spelling);
    if (!id.empty()) {
      const auto found = resources.draw_params.find(id);
      return found == resources.draw_params.end() ? nullptr : &found->second;
    }
  }
  return inherited;
}

PathObject parse_path_object(pugi::xml_node n, const ResourceSet& resources,
                             const DrawParamRes* inherited) {
  PathObject path;
  path.id = attr_string(n, "ID");
  path.boundary = boundary_of(n).value_or(BBox{});
  path.data = attr_string(n, "Data");
  if (path.data.empty()) {
    // OFD's own spelling of path data is the AbbreviatedData element; the Data attribute is
    // what some generators write instead. A path carrying both keeps the attribute.
    path.data = xml::text(xml::child(n, xml::kOfdNs, "AbbreviatedData"));
  }
  const std::optional<std::string_view> width = xml::attr(n, "LineWidth");
  float line_width = 0.0f;
  const DrawParamRes* const draw_param = path_draw_param(n, resources, inherited);
  if (width && parse_real(*width, line_width)) {
    path.line_width_mm = line_width;
  } else if (draw_param != nullptr) {
    // Without its own LineWidth a path takes the width of the draw parameter it references;
    // an absent or unknown reference leaves the OFD default of 1 pt (0.353 mm) in place.
    path.line_width_mm = draw_param->line_width_mm;
  }
  path.stroke = paint_of(n, "StrokeColor", "Stroke");
  path.fill = paint_of(n, "FillColor", "Fill");
  // A path with no colour at all is still visible in every reader: it is stroked in the
  // default ink. Real e-invoices lean on this -- the circled symbol before a capital amount is
  // one such path -- and dropping it silently leaves a gap in the line. `Stroke="false"` still
  // wins, and a path that declares a fill keeps its stroke absent.
  if (!path.stroke && !path.fill) {
    const std::optional<std::string_view> stroke_flag = xml::attr(n, "Stroke");
    const bool stroked = !stroke_flag || !(ascii_iequals(*stroke_flag, "false") || *stroke_flag == "0");
    if (stroked) {
      path.stroke = Paint{};
    }
  }
  path.dash_pattern = attr_string(n, "DashPattern");
  if (path.dash_pattern.empty() && draw_param != nullptr) {
    path.dash_pattern = draw_param->dash_pattern;
  }
  // `Rule` chooses the fill rule; `NonZero` is the default and `Even-Odd` the other value.
  const std::optional<std::string_view> rule = xml::attr(n, "Rule");
  path.even_odd = rule && (ascii_iequals(*rule, "Even-Odd") || ascii_iequals(*rule, "EvenOdd"));
  path.cap_round = attr_is_round(n, "Cap");
  read_clips(n, path.clips);
  path.join_round = attr_is_round(n, "Join");
  path.ctm = ctm_of(n);
  return path;
}

ImageObject parse_image_object(pugi::xml_node n) {
  ImageObject image;
  image.id = attr_string(n, "ID");
  image.resource_id = attr_string(n, "ResourceID");
  image.boundary = boundary_of(n).value_or(BBox{});
  image.ctm = ctm_of(n);
  read_clips(n, image.clips);
  return image;
}

// Element names that carry page content. `CompositeObject` is on the list on purpose: v1 does
// not composite, and walking into one would pull its nested objects into the layer that owns
// it -- which is exactly what skipping it must avoid.
bool is_content_object(std::string_view local) {
  return local == "TextObject" || local == "PathObject" || local == "ImageObject" ||
         local == "CompositeObject";
}

// How many nested containers the layer walk descends through. The bound exists because
// pugixml's parser has no depth limit (see xml.cpp), so a document of ~8k nested wrappers
// would otherwise recurse once per wrapper; 64 is far beyond any real page, where a page
// block rarely sits more than two levels below `ofd:Content`.
constexpr int kMaxContainerDepth = 64;

// Collects the objects under one container -- a layer, or a `ofd:PageBlock` inside one -- into
// `layer`, in document order. CT_Layer extends CT_PageBlock, so a block inside a layer holds the
// layer's own objects and the walk descends into it: a generator that groups a page's content in
// blocks would otherwise show nothing. An object type this viewer does not implement is skipped
// without disturbing its siblings.
void collect_objects(pugi::xml_node parent, Layer& layer, const DrawParamRes* inherited,
                     const ResourceSet& resources, int depth) {
  for (pugi::xml_node child = parent.first_child(); child; child = child.next_sibling()) {
    if (child.type() != pugi::node_element || !xml::is_ofd_namespace(xml::ns_uri(child))) {
      continue;
    }
    if (!object_is_visible(child)) {
      continue;
    }
    const std::string_view local = xml::local_name(child);
    if (local == "PageBlock") {
      // A grouping container, not an object: CT_PageBlock carries no Boundary in the schema, so
      // there is no clip to apply and nothing to place -- only children to reach. The depth bound
      // keeps a hostile document from recursing once per wrapper (see kMaxContainerDepth).
      if (depth < kMaxContainerDepth) {
        collect_objects(child, layer, inherited, resources, depth + 1);
      }
      continue;
    }
    if (local == "TextObject") {
      layer.objects.emplace_back(parse_text_object(child));
    } else if (local == "PathObject") {
      layer.objects.emplace_back(parse_path_object(child, resources, inherited));
    } else if (local == "ImageObject") {
      layer.objects.emplace_back(parse_image_object(child));
    }
  }
}

// Collects one `ofd:Layer` and its objects.
void collect_layer(pugi::xml_node layer_node, std::optional<BBox> clip,
                   const ResourceSet& resources, PageContent& content) {
  Layer layer;
  layer.clip = std::move(clip);
  // CT_Layer's own DrawParam sets the stroke style of the objects under it; an object that
  // names one of its own overrides it.
  const DrawParamRes* inherited = nullptr;
  {
    const std::string id = attr_string(layer_node, "DrawParam");
    if (!id.empty()) {
      const auto found = resources.draw_params.find(id);
      if (found != resources.draw_params.end()) {
        inherited = &found->second;
      }
    }
  }
  collect_objects(layer_node, layer, inherited, resources, 0);
  content.layers.push_back(std::move(layer));
}

// Collects layers in document order, descending through OFD containers (`ofd:Content`, a
// `ofd:PageBlock`, an element from a later revision of the format) and never into a content
// object. A page block hands its Boundary down as the clip of every layer it holds; a block
// whose boundary cannot be read keeps the clip that already applies. `depth` counts the
// containers already descended, so a hostile document cannot make this walk recurse without
// bound (see kMaxContainerDepth).
void collect_layers(pugi::xml_node parent, std::optional<BBox> clip, const ResourceSet& resources,
                    PageContent& content, int depth) {
  for (pugi::xml_node child = parent.first_child(); child; child = child.next_sibling()) {
    if (child.type() != pugi::node_element || !xml::is_ofd_namespace(xml::ns_uri(child))) {
      continue;
    }
    const std::string_view local = xml::local_name(child);
    if (local == "Layer") {
      collect_layer(child, clip, resources, content);
      continue;
    }
    if (is_content_object(local)) {
      continue;
    }
    // Any other OFD element is a container to walk through, up to the depth bound. A layer
    // nested deeper than that is dropped, which costs a hostile document its objects and
    // costs a real one nothing: no page nests containers more than a few levels.
    if (depth >= kMaxContainerDepth) {
      continue;
    }
    const std::optional<BBox> block_clip =
        local == "PageBlock" ? boundary_of(child) : std::nullopt;
    collect_layers(child, block_clip ? block_clip : clip, resources, content, depth + 1);
  }
}

// The page size from the content document's own Area. OFD's PhysicalBox is "x0 y0 x1 y1" and
// the page is its extent, like the document-wide PageArea; an unreadable box leaves both
// sizes at 0 so the caller can fall back to Document.xml.
void read_page_area(pugi::xml_node page_node, PageContent& content) {
  const pugi::xml_node box = xml::child(xml::child(page_node, xml::kOfdNs, "Area"), xml::kOfdNs,
                                        "PhysicalBox");
  std::vector<float> values;
  if (!box || !parse_real_list(xml::text(box), values) || values.size() != std::size_t{4}) {
    return;
  }
  content.width_mm = values[2] - values[0];
  content.height_mm = values[3] - values[1];
}

// The page's `ofd:Template` references, in document order. Only Background layers are laid
// out by this viewer, and an absent ZOrder means Background, so anything that is not
// explicitly Foreground paints behind the page's own content. A reference with no
// TemplateID names no template and is dropped.
void read_templates(pugi::xml_node page_node, PageContent& content) {
  for (const pugi::xml_node node : xml::children(page_node, xml::kOfdNs, "Template")) {
    TemplateRef ref;
    ref.id = attr_string(node, "TemplateID");
    if (ref.id.empty()) {
      continue;
    }
    const std::optional<std::string_view> order = xml::attr(node, "ZOrder");
    ref.background = !order || !ascii_iequals(*order, "Foreground");
    content.templates.push_back(std::move(ref));
  }
}

PageContent parse_page(pugi::xml_node page_node, const ResourceSet& resources) {
  if (page_node.type() != pugi::node_element || !xml::is_ofd_namespace(xml::ns_uri(page_node)) ||
      xml::local_name(page_node) != "Page") {
    throw ContentError("ofd content: root is not an ofd:Page element");
  }
  PageContent content;
  read_page_area(page_node, content);
  read_templates(page_node, content);
  collect_layers(page_node, std::nullopt, resources, content, 0);
  return content;
}

}  // namespace

PageContent parse_content(pugi::xml_node content_root) {
  return parse_content(content_root, ResourceSet{});
}

PageContent parse_content(pugi::xml_node content_root, const ResourceSet& resources) {
  return parse_page(content_root, resources);
}

}  // namespace ofd
