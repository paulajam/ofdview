#include "ofd/paint.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

#include "ofd/numbers.hpp"
#include "ofd/xml.hpp"

namespace ofd {
namespace {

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
      while (index < text.size() && numbers::is_space(text[index])) {
        ++index;
      }
      if (index >= text.size()) {
        break;
      }
      std::size_t end = index;
      while (end < text.size() && !numbers::is_space(text[end])) {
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
    const std::optional<Paint> color = read_paint(segment, "Color");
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
      // The two radii are the ramp's own; a value that does not read leaves the 0 a radial ramp
      // starts from, which the renderer then treats as a filled circle.
      for (const auto& [name, target] :
           {std::pair<std::string_view, float*>{"StartRadius", &gradient.start_radius},
            std::pair<std::string_view, float*>{"EndRadius", &gradient.end_radius}}) {
        const std::optional<std::string_view> text = xml::attr(node, name);
        float value = 0.0f;
        if (text && parse_real(*text, value)) {
          *target = value;
        }
      }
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

}  // namespace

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

// The one place a CT_Color is read, for an object's own colour and for the colour a draw parameter
// carries; `paint_color` is the worker, so a gradient's stops are read by the same rules.
std::optional<Paint> read_paint(pugi::xml_node parent, std::string_view local) {
  return paint_color(parent, local);
}

}  // namespace ofd
