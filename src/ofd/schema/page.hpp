#pragma once

// The page document's model, one type per `Page.xsd` complex type. A field keeps the attribute's
// name and the type's name keeps the schema's, so this file and `docs/OFD-Schema/Page.xsd` can be
// read side by side.
//
// Two kinds of field live here, and the difference matters:
//
//   * A plain value with the schema's default (`alpha`, `visible`, `size`, `read_direction`) --
//     absent means that default, and nothing else can supply it.
//   * An std::optional, where absence is itself an instruction: a pen field a draw parameter may
//     supply (表 34: "如果图元对象有 DrawParam 属性,则用此值覆盖 DrawParam 中对应的值"), a
//     gradient stop whose position the standard distributes, a Boundary the file never wrote
//     (which is not the same as a box of no size).
//
// Nothing in this layer decides how a page is drawn; that is `content.cpp`'s job.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/schema/read.hpp"
#include "ofd/types.hpp"

namespace ofd::schema {

// CT_Layer's `Type` (表 15) and a template's `ZOrder` (表 12). `Body` is not a value `ZOrder`
// accepts; a document that writes it is honoured as Background, with a Legacy diagnostic.
enum class LayerType { Body, Background, Foreground, Custom };
enum class TemplateOrder { Background, Foreground };

// CT_Path's `Rule` (表 35) and the gradient/pattern enumerations (表 28-31).
enum class FillRule { NonZero, EvenOdd };
enum class MapType { Direct, Repeat, Reflect };

// Defined next to `CT_PageBlock`, which a pattern's CellContent is.
struct CT_Pattern;

// The part of CT_Color a gradient stop carries: 8.3.4 says a stop's colour "应是基本颜色", so a
// stop is never itself a gradient.
struct ColorValue {
  // `Value`: one component list, in the colour space's own channel range.
  std::optional<std::vector<float>> value;
  // `Index`: a palette entry, used when `Value` is absent (表 26).
  std::optional<int> index;
  // `ColorSpace`: the resource this colour's channels are read in; the document's DefaultCS when
  // absent.
  std::optional<std::string> color_space;
  // `Alpha`, 0-255, 255 opaque -- the schema's default, not 表 34's for a graphic unit.
  int alpha{255};
};

struct GradientStop {
  // `Position`: absent means the standard distributes it (8.3.4.2) -- the first 0, the last 1.0,
  // the rest evenly inside the intervals their neighbours leave.
  std::optional<float> position;
  ColorValue color;
};

struct CT_AxialShd {
  std::vector<GradientStop> stops;
  MapType map_type{MapType::Direct};
  std::optional<float> map_unit;
  int extend{0};
  Pos start_point;
  Pos end_point;
};

struct CT_RadialShd {
  std::vector<GradientStop> stops;
  MapType map_type{MapType::Direct};
  std::optional<float> map_unit;
  float eccentricity{0};
  float angle{0};
  Pos start_point;
  float start_radius{0};
  Pos end_point;
  float end_radius{0};
  int extend{0};
};

struct CT_GouraudPoint {
  float x{0};
  float y{0};
  int edge_flag{0};
  ColorValue color;
};

struct CT_GouraudShd {
  std::vector<CT_GouraudPoint> points;
  std::optional<ColorValue> back_color;
  std::optional<int> extend;
};

struct CT_LaGouraudShd {
  std::vector<CT_GouraudPoint> points;
  std::optional<ColorValue> back_color;
  int vertices_per_row{0};
  std::optional<int> extend;
};

// CT_Color: a basic colour, or one complex colour -- a pattern or a gradient -- that replaces it.
// `pattern` is a shared pointer because `CT_Pattern` is only complete with `CT_PageBlock`.
struct CT_Color : ColorValue {
  std::optional<std::shared_ptr<CT_Pattern>> pattern;
  std::optional<CT_AxialShd> axial;
  std::optional<CT_RadialShd> radial;
  std::optional<CT_GouraudShd> gouraud;
  std::optional<CT_LaGouraudShd> la_gouraud;

  bool is_solid() const noexcept {
    return !pattern && !axial && !radial && !gouraud && !la_gouraud;
  }
};

// CT_GraphicUnit (表 34). The pen fields stay optional: an object's own value overrides the draw
// parameter it names, and the OFD default is the last answer -- which the resolver applies, not
// this struct.
struct CT_GraphicUnit {
  BBox boundary;
  std::optional<std::string> name;
  bool visible{true};
  std::optional<Matrix> ctm;
  std::optional<std::string> draw_param;
  std::optional<float> line_width;
  std::optional<CapStyle> cap;
  std::optional<JoinStyle> join;
  std::optional<float> miter_limit;
  std::optional<float> dash_offset;
  std::optional<std::vector<float>> dash_pattern;
  int alpha{255};
};

// One CT_Color element. Absent attributes keep their schema meaning; a value that cannot be read
// is one Warning and no value.
CT_Color read_color(const Ctx& ctx, pugi::xml_node element);

// An object's `FillColor`/`StrokeColor`/`Color`: the child element when the document writes one,
// else the same-named attribute, which real generators write (`FillColor="156 82 35"`) and which
// is a Legacy spelling. Writes a Legacy diagnostic in the attribute case.
std::optional<CT_Color> read_color_child(const Ctx& ctx, pugi::xml_node parent,
                                         std::string_view local);

// The attributes of a graphic unit. `clips` and `actions` are added with the objects that need
// them.
CT_GraphicUnit read_graphic_unit(const Ctx& ctx, pugi::xml_node node);

}  // namespace ofd::schema
