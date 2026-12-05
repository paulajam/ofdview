#include "ofd/paint.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <vector>

#include "ofd/resources.hpp"
#include "ofd/schema/page.hpp"

namespace ofd {
namespace {

// The channel count decides the colour model, as the standard's tables do: one component is gray,
// three RGB, four CMYK (表 27). A count this viewer has no model for reads as RGB and the last
// components are ignored.
void assign_components(const std::vector<float>& components, float max_value, Color& out) {
  const std::size_t count = components.size();
  if (count == 1) {
    out.kind = Color::Kind::Gray;
  } else if (count == 4) {
    out.kind = Color::Kind::Cmyk;
  } else {
    out.kind = Color::Kind::Rgb;
  }
  const std::size_t channels = count == 1 ? 1 : count == 4 ? 4 : 3;
  for (std::size_t index = 0; index < channels; ++index) {
    const float value = index < count ? components[index] : 0.0f;
    out.c[index] = max_value > 0.0f ? std::clamp(value / max_value, 0.0f, 1.0f) : value;
  }
}

// The scale a value's components are on. A colour space with a bit depth says it outright; without
// one, the spellings decide: hex is 8-bit by construction, and a component above 1 can only be an
// 8-bit channel, while an all-fraction list is the 0..1 form synthetic documents use.
float component_max(const schema::ColorValue& value, const ColorSpaceRes* color_space) {
  if (value.value_hexed || value.value_whole_hex) {
    return 255.0f;
  }
  if (color_space != nullptr && color_space->bits > 0 && color_space->bits < 32) {
    return static_cast<float>((1u << color_space->bits) - 1u);
  }
  if (value.value) {
    for (const float component : *value.value) {
      if (component > 1.0f || component < 0.0f) {
        return 255.0f;
      }
    }
  }
  return 1.0f;
}

// One CT_Color's solid colour (表 26, 表 27): its `Value`, else the palette entry its `Index`
// selects, else black.
Color decode_color(const schema::ColorValue& value, const ColorSpaceRes* color_space) {
  Color color;
  color.alpha = static_cast<float>(std::clamp(value.alpha, 0, 255)) / 255.0f;
  if (value.value && !value.value->empty()) {
    assign_components(*value.value, component_max(value, color_space), color);
    return color;
  }
  if (color_space != nullptr && value.index && *value.index >= 0 &&
      static_cast<std::size_t>(*value.index) < color_space->palette.size()) {
    const PaletteEntry& entry =
        color_space->palette[static_cast<std::size_t>(*value.index)];
    float max_value = 255.0f;
    if (!entry.hexed && color_space->bits > 0 && color_space->bits < 32) {
      max_value = static_cast<float>((1u << color_space->bits) - 1u);
    }
    // An entry the document wrote and the parser could not read is the black 表 26 falls back to,
    // and it keeps its position so every later index still selects its own colour.
    assign_components(entry.components, max_value, color);
    return color;
  }
  // No Value and no palette entry: every channel is 0, which is black (表 26: "当二者都不出现时,
  // 该颜色各通道的值全部为0").
  color.kind = Color::Kind::Rgb;
  return color;
}

// 8.3.4.2: a segment with no `Position` is distributed -- the first is 0, the last 1.0, and the
// ones between are spread evenly across the interval their written neighbours leave.
std::vector<ofd::GradientStop> distribute_stops(
    const std::vector<schema::GradientStop>& stops, const ColorSpaceRes* color_space) {
  std::vector<float> positions(stops.size(), 0.0f);
  for (std::size_t index = 0; index < stops.size(); ++index) {
    if (stops[index].position) {
      positions[index] = std::clamp(*stops[index].position, 0.0f, 1.0f);
    }
  }
  std::size_t anchor = 0;
  for (std::size_t index = 1; index < stops.size(); ++index) {
    if (!stops[index].position) {
      continue;
    }
    if (index > anchor + 1) {
      const float begin = positions[anchor];
      const float step = (positions[index] - begin) / static_cast<float>(index - anchor);
      for (std::size_t between = anchor + 1; between < index; ++between) {
        positions[between] = begin + step * static_cast<float>(between - anchor);
      }
    }
    anchor = index;
  }
  // Any unwritten run after the last written position is spread out to 1.0 at the end.
  if (!stops.empty() && !stops.back().position) {
    std::size_t start = stops.size() - 1;
    while (start > 0 && !stops[start].position) {
      --start;
    }
    const float begin = stops[start].position ? positions[start] : 0.0f;
    const float step = (1.0f - begin) / static_cast<float>(stops.size() - 1 - start);
    for (std::size_t index = start + 1; index < stops.size(); ++index) {
      positions[index] = begin + step * static_cast<float>(index - start);
    }
  }
  std::vector<ofd::GradientStop> distributed;
  distributed.reserve(stops.size());
  for (std::size_t index = 0; index < stops.size(); ++index) {
    distributed.push_back(
        ofd::GradientStop{positions[index], decode_color(stops[index].color, color_space)});
  }
  return distributed;
}

}  // namespace

std::optional<Paint> paint_from_color(const schema::CT_Color& color,
                                      const ColorSpaceRes* color_space) {
  if (color.axial && !color.axial->stops.empty()) {
    Gradient ramp;
    ramp.kind = Gradient::Kind::Axial;
    ramp.stops = distribute_stops(color.axial->stops, color_space);
    ramp.start_x = color.axial->start_point.x;
    ramp.start_y = color.axial->start_point.y;
    ramp.end_x = color.axial->end_point.x;
    ramp.end_y = color.axial->end_point.y;
    // The schema's default is 0; the reader this viewer is compared against pads, which is what a
    // gradient with no Extend looks like in every document here.
    ramp.extend = color.axial->extend.value_or(1);
    return Paint{ramp.stops.front().color, ramp};
  }
  if (color.radial && !color.radial->stops.empty()) {
    Gradient ramp;
    ramp.kind = Gradient::Kind::Radial;
    ramp.stops = distribute_stops(color.radial->stops, color_space);
    ramp.start_x = color.radial->start_point.x;
    ramp.start_y = color.radial->start_point.y;
    ramp.end_x = color.radial->end_point.x;
    ramp.end_y = color.radial->end_point.y;
    ramp.start_radius = color.radial->start_radius;
    ramp.end_radius = color.radial->end_radius;
    ramp.extend = color.radial->extend.value_or(1);
    return Paint{ramp.stops.front().color, ramp};
  }
  // A colour the document wrote and this layer could not read paints as black, the fallback a
  // reader shows rather than dropping the object that carries it.
  if (color.value_unreadable) {
    return Paint{};
  }
  // A pattern or a Gouraud shading is modelled but not drawn; the solid colour is what the element
  // carries as its fallback, exactly as it was before the ramps existed.
  if (color.value || color.index) {
    return Paint{decode_color(color, color_space), std::nullopt};
  }
  return std::nullopt;
}

}  // namespace ofd
