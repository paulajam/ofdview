#pragma once

// The page content model: a page's Content.xml parsed into layers of text, path and image
// objects. Everything here stays in the millimetres OFD writes: converting to device
// units, applying transformations and resolving resources is the layout layer's job.
//
// Parsing is deliberately tolerant. An attribute that cannot be read keeps its default, an
// object type this viewer does not implement is skipped, and an unknown element is walked
// past -- so one damaged object never costs the rest of the page. Only a document that is
// not an `ofd:Page` document at all is rejected, with ContentError.

#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "ofd/resources.hpp"
#include "ofd/types.hpp"
#include "pugixml.hpp"

namespace ofd {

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

// One of an object's `ofd:Clip` regions: a path and the frame it is drawn in.
//
// A document that wants a shape it cannot draw with one path paints a simpler one and clips it:
// the tree marker on a timeline is a square clipped to a circle, and the arrow at the end of it
// a square clipped to a triangle. Ignoring the clip shows the square.
//
// The path's `Boundary` is its frame the way a graphic unit's is, with one difference: the
// geometry is normalised into it, so a clip written in a source space of its own (a 907 x 680
// source rectangle in a 907 x 680 frame, or a 210 x 297 one in a 124 x 68 frame) lands on the
// box it names rather than at its own scale. `Area`'s `CTM` then carries that frame into the
// object's, whose own Boundary origin puts both on the page.
struct ClipArea {
  std::string data;
  BBox boundary;
  std::optional<Matrix> area_ctm;
  bool even_odd{false};
};

// One `ofd:TextCode`: the text, its origin inside the text object, and the advances OFD
// lists in `DeltaX` and `DeltaY`. Both lists are kept exactly as parsed -- after the
// run-length form is expanded -- even though they may be shorter than the text or empty;
// the layout layer pads them from font metrics. `delta_y_mm` is the vertical advance
// between glyphs, which is how OFD sets the rows of a block (a password area, a vertical
// label) inside a single code.
struct TextCode {
  std::string text;
  float x{0};
  float y{0};
  std::vector<float> delta_x_mm;
  std::vector<float> delta_y_mm;
};

// One `ofd:TextObject`. `size_mm` is the OFD `Size` in millimetres, `alpha` the 0-255
// `Alpha` attribute that multiplies the colour's own opacity. `boundary` places the object
// on the page: its TextCode coordinates are measured from the box's corner, not from the
// page's.
struct TextObject {
  std::string id;
  std::string font_id;
  BBox boundary;
  float size_mm{3.5f};
  Paint fill;
  int alpha{255};
  // `Weight` (400 is the OFD default) and `Italic`; a face of the family that is bold or
  // slanted is what they ask for.
  int weight{400};
  bool italic{false};
  // `HScale`: how far the glyphs are squeezed horizontally, 1.0 by default. The advances the
  // document writes are not scaled with them, which is what makes a title whose characters sit
  // apart render on a narrower face.
  float hscale{1.0f};
  std::optional<Matrix> ctm;
  // The object's `ofd:Clips`: every entry restricts the object further, so they are applied in
  // order as nested clips. Empty when the object draws to its own edge.
  std::vector<ClipArea> clips;
  std::vector<TextCode> codes;
};

// One `ofd:PathObject`. `data` is the OFD path data string verbatim, from the `Data`
// attribute or the `AbbreviatedData` element; `stroke` and `fill` are unset when the object
// paints nothing with them. `dash_pattern` is the `DashPattern` attribute as written, in
// millimetres, and empty when the path is solid. `boundary` translates the path's own
// coordinates onto the page, exactly as it does for a text object.
struct PathObject {
  std::string id;
  std::string data;
  BBox boundary;
  float line_width_mm{0.353f};
  std::optional<Paint> stroke;
  std::optional<Paint> fill;
  std::string dash_pattern;
  bool join_round{false};
  bool cap_round{false};
  // `Rule="Even-Odd"`: which of the two fill rules decides the inside of the path.
  bool even_odd{false};
  std::optional<Matrix> ctm;
  // The object's `ofd:Clips`, as TextObject::clips describes them.
  std::vector<ClipArea> clips;
};

// One `ofd:ImageObject`. `resource_id` names an `ofd:MultiMedia` entry in the resource
// tables; `boundary` is where the image is placed on the page.
struct ImageObject {
  std::string id;
  std::string resource_id;
  BBox boundary;
  std::optional<Matrix> ctm;
  // The object's `ofd:Clips`, as TextObject::clips describes them.
  std::vector<ClipArea> clips;
};

using ContentObject = std::variant<TextObject, PathObject, ImageObject>;

// One `ofd:Layer` with its objects in document order. `clip` is the `Boundary` of the
// `ofd:PageBlock` the layer sits in, carried as the layer's implicit clip rectangle; a
// page-level layer, or a page block whose boundary cannot be read, leaves it unset.
struct Layer {
  std::vector<ContentObject> objects;
  std::optional<BBox> clip;
};

// One `ofd:Template` reference on a page: the `TemplateID` of an `ofd:TemplatePage` that
// Document.xml declares, and whether that page paints behind the page's own content
// (`ZOrder="Background"`, which is also the default OFD gives an absent attribute) or in
// front of it.
struct TemplateRef {
  std::string id;
  bool background{true};
};

// One page's content in document order. A page block has no separate representation: its
// layers are flattened into `layers`, each carrying the block's boundary as its `clip`.
// `background` stays unset because OFD gives the Page element no background colour -- a
// document that wants one paints a filled rectangle like any other object. `templates`
// holds the page's `ofd:Template` references in document order, unresolved: resolving one
// to the template page's own content is the caller's job, because a node alone cannot
// reach the package.
struct PageContent {
  float width_mm{0};
  float height_mm{0};
  std::optional<Color> background;
  std::vector<TemplateRef> templates;
  std::vector<Layer> layers;
};

// Thrown when the node handed to parse_content() is not an `ofd:Page` element.
struct ContentError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// Parses a page's Content.xml root, which must be the `ofd:Page` element; anything else
// throws ContentError. The page size comes from `Area/PhysicalBox`, and a box that cannot
// be read leaves both sizes at 0 so the caller can fall back to the size Document.xml
// declares for the page. Draw-parameter references stay unresolved.
PageContent parse_content(pugi::xml_node content_root);

// The same, resolving each path's `DrawParamID` against `resources`: a path without a
// usable `LineWidth` takes the width of the draw parameter it references. An ID the tables
// do not hold leaves the OFD default of 1 pt (0.353 mm) in place.
PageContent parse_content(pugi::xml_node content_root, const ResourceSet& resources);

}  // namespace ofd
