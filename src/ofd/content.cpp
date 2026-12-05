#include "ofd/content.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/numbers.hpp"
#include "ofd/paint.hpp"
#include "ofd/schema/page.hpp"

namespace ofd {
namespace {

// The chain a document can write is short; the bound is what keeps two parameters that name each
// other from spinning.
constexpr int kMaxDrawParamHops = 32;

// How many nested containers a composite or a page block may hold. pugixml's parser has no depth
// limit of its own, so the walk bounds itself.
constexpr int kMaxContainerDepth = 64;

// Decodes 表 45's escapes: `\` and four hexadecimal digits name a character outside the XML
// encoding's range -- and a space, which its own rule asks to be escaped. A backslash that is not
// followed by four hexadecimal digits is a character of the run, as it always was.
std::uint32_t hex_value(char c) {
  if (c >= '0' && c <= '9') {
    return static_cast<std::uint32_t>(c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return static_cast<std::uint32_t>(c - 'a') + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return static_cast<std::uint32_t>(c - 'A') + 10;
  }
  return 0xFFFFFFFFu;
}

void append_utf8(std::uint32_t code_point, std::string& out) {
  if (code_point < 0x80) {
    out.push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else if (code_point >= 0xD800 && code_point <= 0xDFFF) {
    // A lone surrogate has no UTF-8 form; nothing here can pair it, so it is dropped.
  } else {
    out.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
    out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  }
}

std::string decode_text_escapes(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  std::size_t index = 0;
  while (index < text.size()) {
    if (text[index] == '\\' && index + 4 < text.size()) {
      std::uint32_t value = 0;
      bool usable = true;
      for (std::size_t digit = 1; digit <= 4; ++digit) {
        const std::uint32_t nibble = hex_value(text[index + digit]);
        if (nibble == 0xFFFFFFFFu) {
          usable = false;
          break;
        }
        value = (value << 4) | nibble;
      }
      if (usable) {
        append_utf8(value, out);
        index += 5;
        continue;
      }
    }
    out.push_back(text[index]);
    ++index;
  }
  return out;
}

// 表 34's pen: the width, cap, join, miter limit, dash pattern and where it starts -- each from the
// object's own attribute, then from the draw parameter it names (along that parameter's `Relative`
// chain), then from the OFD default.
struct PenStyle {
  float line_width_mm{0.353f};
  CapStyle cap{CapStyle::Butt};
  JoinStyle join{JoinStyle::Miter};
  float miter_limit{4.234f};
  float dash_offset_mm{0};
  std::string dash_pattern;
};

// One field along a draw parameter's `Relative` chain: the parameter's own value, then the one it
// stands on, and so on.
template <typename T>
std::optional<T> inherited_pen(const DrawParamRes* param, const ResourceSet& resources,
                               const std::optional<T> DrawParamRes::*field) {
  for (int hop = 0; param != nullptr && hop < kMaxDrawParamHops; ++hop) {
    if (const std::optional<T>& value = param->*field; value) {
      return value;
    }
    if (param->relative.empty()) {
      return std::nullopt;
    }
    const auto found = resources.draw_params.find(param->relative);
    param = found == resources.draw_params.end() ? nullptr : &found->second;
  }
  return std::nullopt;
}

PenStyle pen_of(const schema::CT_GraphicUnit& unit, const DrawParamRes* param,
                const ResourceSet& resources) {
  PenStyle pen;
  pen.line_width_mm = unit.line_width.value_or(
      inherited_pen(param, resources, &DrawParamRes::line_width_mm).value_or(0.353f));
  pen.cap = unit.cap.value_or(
      inherited_pen(param, resources, &DrawParamRes::cap).value_or(CapStyle::Butt));
  pen.join = unit.join.value_or(
      inherited_pen(param, resources, &DrawParamRes::join).value_or(JoinStyle::Miter));
  pen.miter_limit = unit.miter_limit.value_or(
      inherited_pen(param, resources, &DrawParamRes::miter_limit).value_or(4.234f));
  pen.dash_offset_mm = unit.dash_offset.value_or(
      inherited_pen(param, resources, &DrawParamRes::dash_offset_mm).value_or(0.0f));
  if (unit.dash_pattern) {
    pen.dash_pattern = format_real_list(*unit.dash_pattern);
  } else if (const std::optional<std::string> inherited =
                 inherited_pen(param, resources, &DrawParamRes::dash_pattern)) {
    pen.dash_pattern = *inherited;
  }
  return pen;
}

// One of the two colours a paint parameter carries, following `Relative` to the parameter it
// stands on: a document that shares one colour between several pens writes the colour once, in
// the base.
std::optional<Paint> draw_param_paint(const DrawParamRes* param, const ResourceSet& resources,
                                     bool fill) {
  for (int hop = 0; param != nullptr && hop < kMaxDrawParamHops; ++hop) {
    const std::optional<Paint>& color = fill ? param->fill_color : param->stroke_color;
    if (color) {
      return color;
    }
    if (param->relative.empty()) {
      return std::nullopt;
    }
    const auto found = resources.draw_params.find(param->relative);
    param = found == resources.draw_params.end() ? nullptr : &found->second;
  }
  return std::nullopt;
}

// The draw parameter a unit takes its style from: its own `DrawParam` when it names one, and
// otherwise the one its layer declares. A reference the tables cannot resolve answers nothing
// rather than the layer's: the document named a parameter, and standing in another one for it
// would paint a colour its author did not write.
const DrawParamRes* object_draw_param(const std::optional<std::string>& id,
                                     const ResourceSet& resources,
                                     const DrawParamRes* inherited) {
  if (!id) {
    return inherited;
  }
  const auto found = resources.draw_params.find(*id);
  return found == resources.draw_params.end() ? nullptr : &found->second;
}

// One CT_Color as a paint, in the colour space its `ColorSpace` names (表 26, 表 27).
std::optional<Paint> paint_of(const std::optional<schema::CT_Color>& color,
                              const ResourceSet& resources) {
  if (!color) {
    return std::nullopt;
  }
  const ColorSpaceRes* const space =
      color->color_space ? resources.color_space(*color->color_space) : nullptr;
  return paint_from_color(*color, space);
}

// 表 46: an X or a Y a code leaves out is the one the code before it carried.
void append_codes(const schema::CT_Text& text, std::vector<TextCode>& codes,
                  std::vector<GlyphMap>& glyph_maps) {
  float x = 0.0f;
  float y = 0.0f;
  for (const schema::CT_TextCode& code : text.codes) {
    if (code.x) {
      x = *code.x;
    }
    if (code.y) {
      y = *code.y;
    }
    TextCode out;
    out.text = decode_text_escapes(code.text);
    out.x = x;
    out.y = y;
    if (code.delta_x) {
      out.delta_x_mm = *code.delta_x;
    }
    if (code.delta_y) {
      out.delta_y_mm = *code.delta_y;
    }
    codes.push_back(std::move(out));
  }
  for (const schema::CT_CGTransform& transform : text.transforms) {
    GlyphMap map;
    map.code_position = transform.code_position;
    map.code_count = transform.code_count;
    map.glyphs = transform.glyphs;
    map.code_index = transform.code_index;
    glyph_maps.push_back(std::move(map));
  }
}

// The glyph outline a text clip area names, without the fields a region that is never painted has
// no use for.
ClipText clip_text_of(const schema::CT_Text& text) {
  ClipText clip;
  clip.font_id = text.font.value_or("");
  clip.boundary = text.boundary;
  clip.has_boundary = true;
  clip.size_mm = text.size;
  clip.weight = text.weight;
  clip.italic = text.italic;
  clip.hscale = text.hscale;
  clip.read_direction = text.read_direction;
  clip.char_direction = text.char_direction;
  clip.ctm = text.ctm;
  append_codes(text, clip.codes, clip.glyph_maps);
  return clip;
}

// 8.4: every area of a `ofd:Clip` adds to that clip's region, and the areas written as a text
// object contribute the outline of its glyphs.
std::vector<ClipArea> clips_of(const std::vector<schema::CT_Clip>& clips) {
  std::vector<ClipArea> out;
  for (const schema::CT_Clip& clip : clips) {
    ClipArea parsed;
    for (const schema::ClipArea& area : clip.areas) {
      if (const auto* path = std::get_if<schema::PathObject>(&area.content)) {
        ClipArea::Area entry;
        entry.data = path->abbreviated_data;
        entry.boundary = path->boundary;
        entry.area_ctm = area.ctm;
        entry.even_odd = path->rule == schema::FillRule::EvenOdd;
        parsed.paths.push_back(std::move(entry));
      } else if (const auto* text = std::get_if<schema::CT_Text>(&area.content)) {
        parsed.texts.push_back(clip_text_of(*text));
      }
    }
    if (!parsed.paths.empty() || !parsed.texts.empty()) {
      out.push_back(std::move(parsed));
    }
  }
  return out;
}

// `ReadDirection` as the clockwise angle 表 47 states; `1` is read as the 90 a generator means.
int read_direction_of(int value) {
  if (value == 1 || value == 90) {
    return 90;
  }
  if (value == 180) {
    return 180;
  }
  if (value == 270) {
    return 270;
  }
  return 0;
}

// A quarter of a turn and its multiples are what `CharDirection` means; anything else leaves the
// characters upright rather than turning them by an angle no reader agrees on.
int char_direction_of(int value) {
  const int turned = value % 360;
  return turned == 90 ? 90 : turned == 180 ? 180 : turned == 270 ? 270 : 0;
}

TextObject text_object_of(const schema::TextObject& text, const ResourceSet& resources,
                          const DrawParamRes* inherited) {
  TextObject object;
  object.id = text.id.value_or("");
  object.font_id = text.font.value_or("");
  object.boundary = text.boundary;
  object.has_boundary = text.has_boundary;
  // A text object that names no Size keeps the OFD default of 3.5 mm, which is what a viewer
  // shows for a unit 表 45 marks required but a document leaves out.
  object.size_mm = text.size > 0.0f ? text.size : 3.5f;
  const DrawParamRes* const param = object_draw_param(text.draw_param, resources, inherited);
  // 表 45: text is filled and not stroked unless the document says otherwise. A fill colour the
  // object writes is the paint; failing that the draw parameter's; failing that the black ink of
  // the standard's default.
  object.fill_on = text.fill.value_or(true);
  object.fill = paint_of(text.fill_color, resources)
                    .value_or(draw_param_paint(param, resources, true).value_or(Paint{}));
  object.stroke_on = text.stroke.value_or(false);
  if (object.stroke_on) {
    object.stroke = paint_of(text.stroke_color, resources)
                        .value_or(draw_param_paint(param, resources, false)
                                      .value_or(Paint{Color{Color::Kind::Rgb, {0, 0, 0, 0}, 0.0f}}));
  }
  const PenStyle pen = pen_of(text, param, resources);
  object.line_width_mm = pen.line_width_mm;
  object.cap = pen.cap;
  object.join = pen.join;
  object.miter_limit = pen.miter_limit;
  object.dash_offset_mm = pen.dash_offset_mm;
  object.dash_pattern = pen.dash_pattern;
  object.alpha = text.alpha;
  object.weight = text.weight;
  object.italic = text.italic;
  object.read_direction = read_direction_of(text.read_direction);
  object.char_direction = char_direction_of(text.char_direction);
  if (text.hscale > 0.0f && text.hscale <= 8.0f) {
    object.hscale = text.hscale;
  }
  object.ctm = text.ctm;
  object.clips = clips_of(text.clips);
  append_codes(text, object.codes, object.glyph_maps);
  return object;
}

PathObject path_object_of(const schema::PathObject& path, const ResourceSet& resources,
                          const DrawParamRes* inherited) {
  PathObject object;
  object.id = path.id.value_or("");
  object.has_boundary = path.has_boundary;
  object.boundary = path.boundary;
  object.data = path.abbreviated_data;
  const DrawParamRes* const param = object_draw_param(path.draw_param, resources, inherited);
  const PenStyle pen = pen_of(path, param, resources);
  object.line_width_mm = pen.line_width_mm;
  object.cap = pen.cap;
  object.join = pen.join;
  object.miter_limit = pen.miter_limit;
  object.dash_offset_mm = pen.dash_offset_mm;
  object.dash_pattern = pen.dash_pattern;
  object.alpha = path.alpha;
  object.even_odd = path.rule == schema::FillRule::EvenOdd;
  object.ctm = path.ctm;
  object.clips = clips_of(path.clips);
  // 表 35: `Stroke` defaults to true and its colour to black, so a path with no colour at all is
  // still drawn in the default ink -- real e-invoices lean on this. `Fill` defaults to false, so a
  // FillColor written without the flag is a colour the file wrote and did not ask to show.
  const bool stroke_on = path.stroke.value_or(true);
  if (stroke_on) {
    std::optional<Paint> stroke = paint_of(path.stroke_color, resources);
    if (!stroke) {
      stroke = draw_param_paint(param, resources, false);
    }
    if (stroke) {
      object.stroke = stroke;
    }
  }
  if (path.fill.value_or(false)) {
    std::optional<Paint> fill = paint_of(path.fill_color, resources);
    if (!fill) {
      fill = draw_param_paint(param, resources, true);
    }
    object.fill = fill;
  }
  // A path that carries a paint of its own is drawn in that paint rather than in a pen nobody
  // named; a stroke with no colour anywhere is the default black ink.
  if (!object.stroke && !object.fill && stroke_on) {
    object.stroke = Paint{};
  }
  return object;
}

ImageObject image_object_of(const schema::ImageObject& image, const ResourceSet& resources) {
  ImageObject object;
  object.id = image.id.value_or("");
  object.has_boundary = image.has_boundary;
  object.boundary = image.boundary;
  object.resource_id = image.resource_id.value_or("");
  object.mask_id = image.image_mask.value_or("");
  object.alpha = image.alpha;
  object.ctm = image.ctm;
  object.clips = clips_of(image.clips);
  if (image.border) {
    ImageBorder border;
    border.line_width_mm = image.border->line_width;
    border.horizonal_corner_radius = image.border->horizonal_corner_radius;
    border.vertical_corner_radius = image.border->vertical_corner_radius;
    border.dash_offset_mm = image.border->dash_offset;
    if (image.border->dash_pattern) {
      border.dash_pattern = *image.border->dash_pattern;
    }
    border.color = image.border->color
                       ? paint_of(image.border->color, resources)
                       : std::nullopt;
    object.border = std::move(border);
  }
  return object;
}

CompositeObject composite_object_of(const schema::CompositeObject& composite,
                                    const ResourceSet& resources, const DrawParamRes* inherited,
                                    int depth);

void append_objects(std::vector<ContentObject>& out,
                    const std::vector<schema::PageObject>& objects,
                    const ResourceSet& resources, const DrawParamRes* inherited, int depth);

CompositeObject composite_object_of(const schema::CompositeObject& composite,
                                    const ResourceSet& resources, const DrawParamRes* inherited,
                                    int depth) {
  CompositeObject object;
  object.id = composite.id.value_or("");
  object.has_boundary = composite.has_boundary;
  object.boundary = composite.boundary;
  object.ctm = composite.ctm;
  object.clips = clips_of(composite.clips);
  const DrawParamRes* const child_inherited =
      object_draw_param(composite.draw_param, resources, inherited);
  if (!composite.inline_objects.empty()) {
    append_objects(object.objects, composite.inline_objects, resources, child_inherited,
                   depth + 1);
  } else if (composite.resource_id && depth < kMaxContainerDepth) {
    // 表 49: the content lives in the `CompositeGraphicUnit` the `ResourceID` names. The inline
    // form above is what documents in the wild write; this is the standard's.
    if (const CompositeUnitRes* const unit = resources.composite_unit(*composite.resource_id)) {
      append_objects(object.objects, unit->objects, resources, child_inherited, depth + 1);
    }
  }
  return object;
}

void append_objects(std::vector<ContentObject>& out,
                    const std::vector<schema::PageObject>& objects,
                    const ResourceSet& resources, const DrawParamRes* inherited, int depth) {
  for (const schema::PageObject& object : objects) {
    if (const auto* text = std::get_if<schema::TextObject>(&object)) {
      if (!text->visible) {
        continue;
      }
      out.emplace_back(text_object_of(*text, resources, inherited));
    } else if (const auto* path = std::get_if<schema::PathObject>(&object)) {
      if (!path->visible) {
        continue;
      }
      out.emplace_back(path_object_of(*path, resources, inherited));
    } else if (const auto* image = std::get_if<schema::ImageObject>(&object)) {
      if (!image->visible) {
        continue;
      }
      out.emplace_back(image_object_of(*image, resources));
    } else if (const auto* block = std::get_if<std::shared_ptr<schema::PageBlock>>(&object)) {
      // CT_Layer extends CT_PageBlock: a block inside a layer holds the layer's own objects, in
      // document order. A block only groups -- it clips nothing.
      if (*block != nullptr && depth < kMaxContainerDepth) {
        append_objects(out, (*block)->objects, resources, inherited, depth + 1);
      }
    } else if (const auto* composite = std::get_if<std::shared_ptr<schema::CompositeObject>>(
                   &object)) {
      if (*composite == nullptr || !(*composite)->visible) {
        continue;
      }
      out.emplace_back(std::make_shared<CompositeObject>(
          composite_object_of(**composite, resources, inherited, depth)));
    }
  }
}

// `Layer/@Type` decides the slot. `Custom` has no order of its own in the schema, so it paints
// where a Body layer would, in document order among them.
PaintOrder order_of(schema::LayerType type) {
  switch (type) {
    case schema::LayerType::Background:
      return PaintOrder::Background;
    case schema::LayerType::Foreground:
      return PaintOrder::Foreground;
    case schema::LayerType::Body:
    case schema::LayerType::Custom:
      break;
  }
  return PaintOrder::Body;
}

PaintOrder order_of(schema::TemplateOrder order) {
  switch (order) {
    case schema::TemplateOrder::Background:
      return PaintOrder::Background;
    case schema::TemplateOrder::Foreground:
      return PaintOrder::Foreground;
    case schema::TemplateOrder::Body:
      break;
  }
  return PaintOrder::Body;
}

}  // namespace

PageContent page_from_schema(const schema::Page& page, const ResourceSet& resources,
                             schema::Diagnostics* diagnostics) {
  PageContent content;
  (void)diagnostics;
  if (page.area) {
    content.width_mm = page.area->physical_box.w;
    content.height_mm = page.area->physical_box.h;
  }
  for (const schema::PageTemplateRef& reference : page.templates) {
    TemplateRef ref;
    ref.id = reference.template_id;
    ref.order = order_of(reference.z_order);
    content.templates.push_back(std::move(ref));
  }
  for (const schema::Layer& layer : page.layers) {
    Layer parsed;
    parsed.order = order_of(layer.type);
    parsed.clip = layer.block_boundary;
    const DrawParamRes* inherited = nullptr;
    if (layer.draw_param) {
      const auto found = resources.draw_params.find(*layer.draw_param);
      if (found != resources.draw_params.end()) {
        inherited = &found->second;
      }
    }
    append_objects(parsed.objects, layer.objects, resources, inherited, 0);
    content.layers.push_back(std::move(parsed));
  }
  return content;
}

PageContent parse_content(pugi::xml_node content_root) {
  return parse_content(content_root, ResourceSet{}, nullptr);
}

PageContent parse_content(pugi::xml_node content_root, const ResourceSet& resources,
                          schema::Diagnostics* diagnostics) {
  schema::Page page;
  try {
    page = schema::parse_page(content_root, diagnostics);
  } catch (const schema::SchemaError& error) {
    throw ContentError(error.what());
  }
  return page_from_schema(page, resources, diagnostics);
}

void inherit_page_area(PageContent& page, const PageContent& template_page) {
  if (!(page.width_mm > 0.0f)) {
    page.width_mm = template_page.width_mm;
  }
  if (!(page.height_mm > 0.0f)) {
    page.height_mm = template_page.height_mm;
  }
}

}  // namespace ofd
