#pragma once

// Colours and paints, and the one reader that turns the text OFD writes them as into them. Both a
// content document and a resource document carry CT_Color -- an object's own `FillColor`, a draw
// parameter's colours -- so the code that knows the spelling lives here rather than in either of
// them.

#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "pugixml.hpp"

namespace ofd {

// The schema model's colour, and the resource entry its channels are read in. Forward declarations
// keep this header free of the model's own includes: every layer that paints includes this one.
namespace schema {
struct CT_Color;
}  // namespace schema
struct ColorSpaceRes;

// A colour as a content attribute writes it: components in the 0..1 range the file uses
// (not converted to 8-bit and not clamped) plus a separate opacity.
struct Color {
  enum class Kind { Gray, Rgb, Cmyk };
  Kind kind{Kind::Rgb};
  float c[4]{0, 0, 0, 0};
  float alpha{1.0f};
};

// One stop of a gradient: where it sits along the gradient's own axis, 0 to 1, and its colour.
struct GradientStop {
  float position{0};
  Color color;
};

// One of CT_Color's gradient children: a linear (`AxialShd`) or concentric (`RadialShd`) ramp.
// The points and radii are in the object's own frame -- page millimetres measured from the
// object's `Boundary` origin, which is the space `Boundary` itself is written in -- so a
// gradient sweeps across the page while the objects it paints stay where they are. `extend`
// is the schema's 0..3: none, pad, repeat, reflect, with pad (1) the one a reader uses when
// the attribute is absent.
struct Gradient {
  enum class Kind { Axial, Radial };
  Kind kind{Kind::Axial};
  std::vector<GradientStop> stops;
  float start_x{0};
  float start_y{0};
  float end_x{0};
  float end_y{0};
  // `RadialShd` only: the radius the ramp starts and ends at.
  float start_radius{0};
  float end_radius{0};
  int extend{1};
};

// A paint: a solid colour, or a gradient. `color` is the solid colour in the first case and the
// gradient's first stop in the second, so a renderer or a view of the model that cannot draw a
// gradient still paints the object instead of dropping it.
struct Paint {
  Color color;
  std::optional<Gradient> gradient;

  Paint() = default;
  // A colour is a paint, so a solid colour reads as one where a paint is expected.
  Paint(const Color& solid) : color(solid) {}  // NOLINT: implicit on purpose
  Paint(const Color& solid, std::optional<Gradient> ramp)
      : color(solid), gradient(std::move(ramp)) {}
};

// One colour value: a component list (`156 82 35`, `1 0 0`, `0.5`), whose components may each be
// hex (`#ee #20 #25`, `#0 #0 #0`), or a whole colour in hex (`#RRGGBB`, `#RGB`). A value that is
// neither falls back to opaque black, so an unreadable colour shows up as black ink instead of
// dropping the object that carries it.
Color parse_color(std::string_view text);

// One CT_Color (表 26, 表 27) as the paint the renderer draws: `Value` on the channel scale its
// colour space declares -- or, for a colour the document never names a space for, the scale its
// own components imply -- else the palette entry `Index` selects, else black. `Alpha` becomes the
// colour's opacity. A gradient child becomes the ramp, with its first stop as the paint's solid
// fallback; a complex colour this viewer cannot draw (a pattern, a Gouraud shading) falls back to
// that solid colour, and a colour with nothing at all is no paint.
std::optional<Paint> paint_from_color(const schema::CT_Color& color,
                                      const ColorSpaceRes* color_space);

// The paint an attribute or child element named `local` carries -- `FillColor`, `StrokeColor`,
// `Color` -- including CT_Color's own `Alpha` and its `AxialShd`/`RadialShd` gradients. Unset when
// the node carries none, which is what lets a caller fall back to an inherited paint.
std::optional<Paint> read_paint(pugi::xml_node parent, std::string_view local);

}  // namespace ofd
