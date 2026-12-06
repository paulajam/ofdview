#pragma once

// The page content model: a page's Content.xml parsed into layers of text, path and image
// objects. Everything here stays in the millimetres OFD writes: converting to device
// units, applying transformations and resolving resources is the layout layer's job.
//
// Parsing is deliberately tolerant. An attribute that cannot be read keeps its default, an
// object type this viewer does not implement is skipped, and an unknown element is walked
// past -- so one damaged object never costs the rest of the page. Only a document that is
// not an `ofd:Page` document at all is rejected, with ContentError.

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "ofd/paint.hpp"
#include "ofd/resources.hpp"
#include "ofd/types.hpp"
#include "pugixml.hpp"

namespace ofd {

namespace schema {
class Diagnostics;
struct Page;
}  // namespace schema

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

// One `ofd:CGTransform` (11.4): the `code_count` characters that start `code_position`
// characters into a TextCode are drawn with `glyphs`, which index the font's own glyph table. A
// generator writes it to hand the glyphs over as the original layouter chose them -- ligatures,
// contextual forms, and most usefully the glyphs of a subset that lost its `cmap`.
// `code_position` counts characters, not bytes, from the first character of `code_index`'s
// TextCode: 表 48 says "TextCode 中字符编码的起始位置", and the schema groups each code's transforms
// immediately before it. `glyphs` need not be as long as the characters it covers: a ligature is
// two characters and one glyph, a decomposed vowel one character and two glyphs.
struct GlyphMap {
  int code_position{0};
  int code_count{0};
  std::vector<std::uint16_t> glyphs;
  // The TextCode of the object this entry belongs to, counted from 0 in document order.
  int code_index{0};
};

// A clip region written as a `Text` area (8.4, 表 33): the glyphs of a text object, whose outlines
// are the region.
struct ClipText {
  std::string font_id;
  BBox boundary;
  float size_mm{3.5f};
  int weight{400};
  bool italic{false};
  float hscale{1.0f};
  int read_direction{0};
  int char_direction{0};
  std::optional<Matrix> ctm;
  std::vector<TextCode> codes;
  std::vector<GlyphMap> glyph_maps;
};

// One `ofd:Clip` region (8.4): the areas the document named, which together make the region -- "最终
// 的裁剪范围是各个分路径的并集", the union of them all.
//
// A document that wants a shape it cannot draw with one path paints a simpler one and clips it:
// the tree marker on a timeline is a square clipped to a circle, and the arrow at the end of it
// a square clipped to a triangle. Ignoring the clip shows the square.
struct ClipArea {
  // One area written as a path. Its `Boundary` is its frame the way a graphic unit's is, with one
  // difference: the geometry is normalised into it, so a clip written in a source space of its own
  // (a 907 x 680 source rectangle in a 907 x 680 frame, or a 210 x 297 one in a 124 x 68 frame)
  // lands on the box it names rather than at its own scale. `Area`'s `CTM` then carries that frame
  // into the object's, whose own Boundary origin puts both on the page.
  struct Area {
    std::string data;
    BBox boundary;
    std::optional<Matrix> area_ctm;
    bool even_odd{false};
  };
  std::vector<Area> paths;
  // One area written as a text object: the region is the outline of its glyphs. Only the fields
  // that decide those outlines are kept -- a region that is never painted has no use for a colour.
  std::vector<ClipText> texts;
};

// One `ofd:TextObject`. `size_mm` is the OFD `Size` in millimetres, `alpha` the 0-255
// `Alpha` attribute that multiplies the colour's own opacity. `boundary` places the object
// on the page: its TextCode coordinates are measured from the box's corner, not from the
// page's.
struct TextObject {
  std::string id;
  std::string font_id;
  BBox boundary;
  // Whether the file wrote `Boundary` at all. The attribute is optional, and its absence means
  // the text starts at the object's own corner, with nothing clipping it; a written box of no
  // width or no height is the opposite -- an area with nothing in it, which shows nothing. The
  // two would otherwise arrive as the same four zeros.
  bool has_boundary{false};
  float size_mm{3.5f};
  Paint fill;
  // `Fill` and `Stroke` (CT_Text): text is filled and not stroked unless the document says
  // otherwise, and `Stroke="true" Fill="false"` is the hollow title -- letters drawn as their
  // outline, `line_width_mm` wide, in `stroke`. A stroke the object does not colour itself is the
  // pen of the draw parameter it answers to, and failing that the default ink.
  bool fill_on{true};
  bool stroke_on{false};
  Paint stroke;
  float line_width_mm{0.353f};
  // The rest of 表 34's pen, which a text object strokes with exactly as a path does: the dash
  // pattern as written (millimetres, empty when the outline is solid), where it starts, how far a
  // mitered corner may reach, and the end-cap and corner styles.
  std::string dash_pattern;
  float dash_offset_mm{0};
  float miter_limit{4.234f};
  CapStyle cap{CapStyle::Butt};
  JoinStyle join{JoinStyle::Miter};
  int alpha{255};
  // `Weight` (400 is the OFD default) and `Italic`; a face of the family that is bold or
  // slanted is what they ask for.
  int weight{400};
  bool italic{false};
  // `ReadDirection` (表 47): the clockwise angle to the line the object's text runs along, so 90
  // sets one character a row down the page, 270 one a row up it, and 180 walks the pen leftwards.
  // 0 (the default) is left to right.
  int read_direction{0};
  // `CharDirection`: how far each character is turned on its own row, in degrees clockwise --
  // 90 is a label whose glyphs lie on their side. 0 leaves them upright.
  int char_direction{0};
  // `HScale`: how far the glyphs are squeezed horizontally, 1.0 by default. The advances the
  // document writes are not scaled with them, which is what makes a title whose characters sit
  // apart render on a narrower face.
  float hscale{1.0f};
  std::optional<Matrix> ctm;
  // The object's `ofd:Clips`: every entry restricts the object further, so they are applied in
  // order as nested clips. Empty when the object draws to its own edge.
  std::vector<ClipArea> clips;
  std::vector<TextCode> codes;
  // The object's `ofd:CGTransform` entries, in document order. Empty when the document left
  // the characters to the font's `cmap`.
  std::vector<GlyphMap> glyph_maps;
};

// One `ofd:PathObject`. `data` is the OFD path data string verbatim, from the `Data`
// attribute or the `AbbreviatedData` element; `stroke` and `fill` are unset when the object
// paints nothing with them. `dash_pattern` is the `DashPattern` attribute as written, in
// millimetres, and empty when the path is solid. `boundary` translates the path's own
// coordinates onto the page, exactly as it does for a text object.
struct PathObject {
  std::string id;
  // Whether the file wrote `Boundary`: 表 34's bounding rectangle, which clips the unit. Absent,
  // the path starts at the object's own origin and nothing clips it.
  bool has_boundary{false};
  std::string data;
  BBox boundary;
  float line_width_mm{0.353f};
  // The object's `Alpha`, 0-255, multiplied into both paints: a watermark written as a path is
  // the same ink at 40 rather than opaque black.
  int alpha{255};
  std::optional<Paint> stroke;
  std::optional<Paint> fill;
  std::string dash_pattern;
  // `DashOffset` (millimetres) is where the dash pattern starts, and `MiterLimit` how far a
  // mitered corner may reach. Both fall back to the draw parameter and then to the OFD default.
  float dash_offset_mm{0};
  float miter_limit{4.234f};
  // `Cap` and `Join`: the end-cap and corner styles, OFD defaults Butt and Miter. Square caps and
  // bevel joins are visibly different from Butt and Miter and are not rounded off to them.
  CapStyle cap{CapStyle::Butt};
  JoinStyle join{JoinStyle::Miter};
  // `Rule="Even-Odd"`: which of the two fill rules decides the inside of the path.
  bool even_odd{false};
  std::optional<Matrix> ctm;
  // The object's `ofd:Clips`, as TextObject::clips describes them.
  std::vector<ClipArea> clips;
};

// One image's `ofd:Border` (表 43): the frame drawn around a picture. Modelled so the model says
// what the document said; the layout does not draw it yet.
struct ImageBorder {
  float line_width_mm{0.353f};
  float horizonal_corner_radius{0};
  float vertical_corner_radius{0};
  float dash_offset_mm{0};
  std::vector<float> dash_pattern;
  std::optional<Paint> color;
};

// One `ofd:ImageObject`. `resource_id` names an `ofd:MultiMedia` entry in the resource
// tables; `boundary` is where the image is placed on the page.
struct ImageObject {
  std::string id;
  // Whether the file wrote `Boundary`. Absent, there is no destination rectangle to draw into
  // and nothing to clip to.
  bool has_boundary{false};
  std::string resource_id;
  // `ImageMask`: the 二值图 that cuts the picture out, named as another MultiMedia resource --
  // a light pixel keeps the picture's, a dark one hides it (表 43). Empty when the object has
  // none.
  std::string mask_id;
  BBox boundary;
  // The object's `Alpha`, 0-255: a picture's own pixels are unchanged, but the whole picture is
  // laid down this transparent -- how a watermark image is written.
  int alpha{255};
  std::optional<Matrix> ctm;
  // The object's `ofd:Clips`, as TextObject::clips describes them.
  std::vector<ClipArea> clips;
  // `Border` (表 43), unset when the picture has none.
  std::optional<ImageBorder> border;
};

// One `ofd:CompositeObject` (第 13 章): a group drawn as one unit, with its own `Boundary`, `CTM`
// and `Clips`, whose content is the other objects it holds. The standard puts that content in a
// vector-image resource the `ResourceID` names and gives the object no children of its own; the
// documents that carry composites in practice -- both samples here, and what generators write --
// write the objects inline instead. Both forms are read: `content.cpp` takes the inline children
// when there are any, and otherwise follows the `ResourceID` into the resource tables.
//
// The children's coordinates are the composite's own: an object at (0, 0) inside a composite whose
// Boundary starts at (41, 47) lands at (41, 47) on the page, and the composite's CTM turns the
// whole group about that origin. A composite may hold composites, and the frames compose.
struct CompositeObject;

// The objects a page block can hold, in the order it holds them. A composite is held by a shared
// pointer because it holds a vector of these in turn -- a variant cannot hold a type that holds the
// variant -- and sharing keeps the whole tree copyable, which is what a test that builds a page by
// value wants. Parsed content is never modified, so the sharing costs nothing.
using ContentObject =
    std::variant<TextObject, PathObject, ImageObject, std::shared_ptr<CompositeObject>>;

struct CompositeObject {
  std::string id;
  // Whether the file wrote `Boundary`: the area the group is drawn in, in the container's own
  // coordinates (表 34: "页面坐标或其他容器坐标").
  bool has_boundary{false};
  BBox boundary;
  std::optional<Matrix> ctm;
  std::vector<ClipArea> clips;
  // The group's content, in paint order.
  std::vector<ContentObject> objects;
};

// One `ofd:Layer` with its objects in document order. `clip` is the `Boundary` of the
// `ofd:PageBlock` the layer sits in, carried as the layer's implicit clip rectangle; a
// page-level layer, or a page block whose boundary cannot be read, leaves it unset.
struct Layer {
  std::vector<ContentObject> objects;
  std::optional<BBox> clip;
  // `Type`: which slot of the page this layer paints in. A Background layer paints under every
  // Body layer wherever it appears in the document, and a Foreground one over all of them.
  PaintOrder order{PaintOrder::Body};
};

// One `ofd:Template` reference on a page: the `TemplateID` of an `ofd:TemplatePage` that
// Document.xml declares, and the slot it paints in. `ZOrder="Background"` -- also the default
// for an absent attribute -- paints it under the page's Background layers, `Body` under the Body
// layers, and `Foreground` over everything.
struct TemplateRef {
  std::string id;
  PaintOrder order{PaintOrder::Background};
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
// throws ContentError. The page size comes from `Area/PhysicalBox` (ST_Box "x y w h"), and a
// box that cannot be read leaves both sizes at 0 so the caller can fall back to a template's
// area and then to the size Document.xml declares for the page. Draw-parameter references
// stay unresolved.
PageContent parse_content(pugi::xml_node content_root);

// The same, resolving every reference against `resources`: a path or text object without a
// usable pen field takes the one its draw parameter names (along that parameter's `Relative`
// chain), a colour names its `ColorSpace` there, and an image names its `MultiMedia` there.
// `diagnostics`, when not null, receives what the parse layer could not read.
PageContent parse_content(pugi::xml_node content_root, const ResourceSet& resources,
                          schema::Diagnostics* diagnostics = nullptr);

// The page tree as the layout input, without the XML in between: the seam a test or a caller
// that already has the schema model uses. `parse_content` is the two-line wrapper over it. The
// diagnostics sink belongs to `schema::parse_page`, which runs before this call, so this resolver
// has none to write to.
PageContent page_from_schema(const schema::Page& page, const ResourceSet& resources);

// 表 12: a page that writes no `Area` of its own uses its template page's, and only when the
// template writes none either does the document's PageArea answer. `template_page`'s area is
// copied only when this page has none, so calling it once per referenced template keeps the
// first one that has one.
void inherit_page_area(PageContent& page, const PageContent& template_page);

}  // namespace ofd
