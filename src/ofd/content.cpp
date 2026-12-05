#include "ofd/content.hpp"

#include "ofd/numbers.hpp"
#include "ofd/paint.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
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

// The geometry of one `ofd:Clip/ofd:Area`. GB/T 33190 writes it as a `PathObject` -- that is what
// real documents carry, and what the reference readers draw -- while an older schema revision
// spelled the same thing as a bare `Path`. Both are the area's shape, and a document may use
// either, so a reader that knows only one of them silently paints the object whole: a timeline
// marker that should be cut to a circle comes out a square.
pugi::xml_node clip_area_path(pugi::xml_node area) {
  pugi::xml_node path = xml::child(area, xml::kOfdNs, "PathObject");
  if (!path) {
    path = xml::child(area, xml::kOfdNs, "Path");
  }
  return path;
}

// The text object a `Clip` area names (8.4 and 表 33: an area is "一个图形对象或文字对象"). Declared
// here because a text area is parsed exactly as a text object is, and the object parser below asks
// this layer for its own clips.
TextObject parse_text_object(pugi::xml_node n, const ResourceSet& resources,
                             const DrawParamRes* inherited);

// The glyph outline a text area names, without the fields a region that is never painted has no
// use for.
ClipText clip_text_of(const TextObject& text) {
  ClipText clip;
  clip.font_id = text.font_id;
  clip.boundary = text.boundary;
  clip.has_boundary = text.has_boundary;
  clip.size_mm = text.size_mm;
  clip.weight = text.weight;
  clip.italic = text.italic;
  clip.hscale = text.hscale;
  clip.read_direction = text.read_direction;
  clip.char_direction = text.char_direction;
  clip.ctm = text.ctm;
  clip.codes = text.codes;
  clip.glyph_maps = text.glyph_maps;
  return clip;
}

// One object's `ofd:Clips`. 8.4: "一个裁剪区可由多个分路径(Area)组成，最终的裁剪范围是各个分路径的并集"
// -- every area of a `Clip` adds to that clip's region, so all of them are kept: taking only the
// first left the region short, and ignoring a text area dropped it altogether.
void read_clips(pugi::xml_node n, const ResourceSet& resources, const DrawParamRes* inherited,
                std::vector<ClipArea>& out) {
  const pugi::xml_node clips = xml::child(n, xml::kOfdNs, "Clips");
  if (!clips) {
    return;
  }
  for (const pugi::xml_node clip : xml::children(clips, xml::kOfdNs, "Clip")) {
    ClipArea parsed;
    for (const pugi::xml_node area : xml::children(clip, xml::kOfdNs, "Area")) {
      if (const pugi::xml_node path = clip_area_path(area)) {
        ClipArea::Area entry;
        entry.data = attr_string(path, "Data");
        if (entry.data.empty()) {
          entry.data = xml::text(xml::child(path, xml::kOfdNs, "AbbreviatedData"));
        }
        if (entry.data.empty()) {
          continue;
        }
        entry.boundary = boundary_of(path).value_or(BBox{});
        entry.area_ctm = ctm_of(area);
        const std::optional<std::string_view> rule = xml::attr(path, "Rule");
        entry.even_odd =
            rule && (ascii_iequals(*rule, "Even-Odd") || ascii_iequals(*rule, "EvenOdd"));
        parsed.paths.push_back(std::move(entry));
        continue;
      }
      if (const pugi::xml_node text = xml::child(area, xml::kOfdNs, "Text")) {
        parsed.texts.push_back(clip_text_of(parse_text_object(text, resources, inherited)));
      }
    }
    if (!parsed.paths.empty() || !parsed.texts.empty()) {
      out.push_back(std::move(parsed));
    }
  }
}

// `Fill="false"`/`Stroke="false"`: OFD keeps the colour in the file and switches the paint off,
// and such a unit must not be painted -- not with a colour of its own, and not with the one its
// draw parameter or its layer would lend it.
bool paint_off(pugi::xml_node n, std::string_view flag_attr) {
  const std::optional<std::string_view> flag = xml::attr(n, flag_attr);
  return flag && (ascii_iequals(*flag, "false") || *flag == "0");
}

// One of the two colours a paint parameter carries, following `Relative` to the parameter it
// stands on: a document that shares one colour between several pens writes the colour once, in
// the base. Bounded, because two parameters may name each other.
std::optional<Paint> draw_param_paint(const DrawParamRes* param, const ResourceSet& resources,
                                      bool fill) {
  // The chain a document can write is short; the bound is what keeps a loop from spinning.
  constexpr int kMaxDrawParamHops = 32;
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

// `Cap` and `Join` name the end-cap and corner styles. Only the schema's own spellings are taken;
// anything else reads as absent, so the draw parameter and then the OFD default answer instead of
// a value the document did not write.
std::optional<CapStyle> cap_of(pugi::xml_node n) {
  const std::optional<std::string_view> text = xml::attr(n, "Cap");
  if (!text) {
    return std::nullopt;
  }
  if (ascii_iequals(*text, "Round")) {
    return CapStyle::Round;
  }
  if (ascii_iequals(*text, "Square")) {
    return CapStyle::Square;
  }
  if (ascii_iequals(*text, "Butt")) {
    return CapStyle::Butt;
  }
  return std::nullopt;
}

std::optional<JoinStyle> join_of(pugi::xml_node n) {
  const std::optional<std::string_view> text = xml::attr(n, "Join");
  if (!text) {
    return std::nullopt;
  }
  if (ascii_iequals(*text, "Round")) {
    return JoinStyle::Round;
  }
  if (ascii_iequals(*text, "Bevel")) {
    return JoinStyle::Bevel;
  }
  if (ascii_iequals(*text, "Miter")) {
    return JoinStyle::Miter;
  }
  return std::nullopt;
}

// One pen field along a draw parameter's `Relative` chain: the parameter's own value, then the one
// it stands on, and so on. Unset when no parameter in the chain writes the field, which leaves the
// OFD default to the caller. Bounded, because two parameters may name each other.
template <typename T>
std::optional<T> inherited_pen(const DrawParamRes* param, const ResourceSet& resources,
                               const std::optional<T> DrawParamRes::*field) {
  constexpr int kMaxDrawParamHops = 32;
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

// 表 34's pen: the width, cap, join, miter limit, dash pattern and where it starts -- each from the
// object's own attribute, then from the draw parameter it names (along that parameter's `Relative`
// chain), then from the OFD default. Every 图元 strokes with the same pen, so a path and a text
// object read it here rather than each spelling the override out again.
struct PenStyle {
  float line_width_mm{0.353f};
  CapStyle cap{CapStyle::Butt};
  JoinStyle join{JoinStyle::Miter};
  float miter_limit{4.234f};
  float dash_offset_mm{0};
  std::string dash_pattern;
};

PenStyle read_pen(pugi::xml_node n, const DrawParamRes* draw_param, const ResourceSet& resources) {
  PenStyle pen;
  float line_width = 0.0f;
  if (const std::optional<std::string_view> width = xml::attr(n, "LineWidth");
      width && parse_real(*width, line_width)) {
    pen.line_width_mm = line_width;
  } else if (const std::optional<float> inherited_width =
                 inherited_pen(draw_param, resources, &DrawParamRes::line_width_mm)) {
    pen.line_width_mm = *inherited_width;
  }
  if (const std::optional<CapStyle> cap = cap_of(n)) {
    pen.cap = *cap;
  } else if (const std::optional<CapStyle> inherited_cap =
                 inherited_pen(draw_param, resources, &DrawParamRes::cap)) {
    pen.cap = *inherited_cap;
  }
  if (const std::optional<JoinStyle> join = join_of(n)) {
    pen.join = *join;
  } else if (const std::optional<JoinStyle> inherited_join =
                 inherited_pen(draw_param, resources, &DrawParamRes::join)) {
    pen.join = *inherited_join;
  }
  float miter_limit = 0.0f;
  if (const std::optional<std::string_view> text = xml::attr(n, "MiterLimit");
      text && parse_real(*text, miter_limit)) {
    pen.miter_limit = miter_limit;
  } else if (const std::optional<float> inherited_limit =
                 inherited_pen(draw_param, resources, &DrawParamRes::miter_limit)) {
    pen.miter_limit = *inherited_limit;
  }
  float dash_offset = 0.0f;
  if (const std::optional<std::string_view> text = xml::attr(n, "DashOffset");
      text && parse_real(*text, dash_offset)) {
    pen.dash_offset_mm = dash_offset;
  } else if (const std::optional<float> inherited_offset =
                 inherited_pen(draw_param, resources, &DrawParamRes::dash_offset_mm)) {
    pen.dash_offset_mm = *inherited_offset;
  }
  // `DashPattern` is a list of lengths, not a number: read as written and resolved by the layout
  // layer, which turns it into the renderer's own dash lengths.
  std::string pattern = attr_string(n, "DashPattern");
  if (pattern.empty()) {
    const auto inherited_pattern = inherited_pen(draw_param, resources, &DrawParamRes::dash_pattern);
    if (inherited_pattern) {
      pattern = *inherited_pattern;
    }
  }
  pen.dash_pattern = std::move(pattern);
  return pen;
}

// The draw parameter a unit takes its style from: its own `DrawParam` -- or the `DrawParamID`
// spelling some generators use -- when it carries one, and otherwise the one its layer declares,
// since CT_Layer carries the attribute too and the schema's intent is that a layer sets the style
// of the objects in it. A reference the tables cannot resolve answers nothing rather than the
// layer's: the document named a parameter, and standing in another one for it would paint a
// colour its author did not write.
const DrawParamRes* object_draw_param(pugi::xml_node n, const ResourceSet& resources,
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

// The text colour: OFD writes it as `FillColor`, with `Color` as the spelling some generators use,
// and a text with neither takes the colour of the draw parameter it answers to -- its own, or the
// one its layer declares. A stamp leans on this: the red of the ring, the star and the curved text
// is written once, in the layer's draw parameter. Without any of them text paints opaque black.
Paint text_fill(pugi::xml_node n, const DrawParamRes* draw_param, const ResourceSet& resources) {
  if (const std::optional<Paint> fill = read_paint(n, "FillColor")) {
    return *fill;
  }
  if (const std::optional<Paint> color = read_paint(n, "Color")) {
    return *color;
  }
  if (const std::optional<Paint> inherited = draw_param_paint(draw_param, resources, true)) {
    return *inherited;
  }
  return Paint{};
}

// One four-digit hexadecimal escape. 表 45 writes a character outside the XML encoding's range --
// and a space -- as `\` and four hexadecimal digits, so `\0020` is the space its own rule asks to
// be escaped.
bool parse_hex_escape(std::string_view digits, std::uint32_t& value) {
  if (digits.size() != 4) {
    return false;
  }
  value = 0;
  for (const char c : digits) {
    std::uint32_t digit = 0;
    if (c >= '0' && c <= '9') {
      digit = static_cast<std::uint32_t>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = static_cast<std::uint32_t>(c - 'a') + 10;
    } else if (c >= 'A' && c <= 'F') {
      digit = static_cast<std::uint32_t>(c - 'A') + 10;
    } else {
      return false;
    }
    value = (value << 4) | digit;
  }
  return true;
}

// The UTF-8 bytes of one code point. A surrogate or a value out of range is not text, so the
// escape is kept as the document wrote it rather than turned into bytes no reader can decode.
void append_utf8(std::uint32_t code_point, std::string& out) {
  if (code_point < 0x80) {
    out.push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else if (code_point >= 0xD800 && code_point <= 0xDFFF) {
    // A lone surrogate has no UTF-8 form; nothing here can pair it, so it is dropped.
    return;
  } else {
    out.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
    out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  }
}

// `text` with 表 45's escapes resolved. A backslash that is not followed by four hexadecimal digits
// is a character of the run, as it always was, so a document that needs a literal backslash keeps
// it.
std::string decode_text_escapes(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  std::size_t index = 0;
  while (index < text.size()) {
    std::uint32_t value = 0;
    if (text[index] == '\\' && index + 4 < text.size() &&
        parse_hex_escape(text.substr(index + 1, 4), value)) {
      append_utf8(value, out);
      index += 5;
      continue;
    }
    out.push_back(text[index]);
    ++index;
  }
  return out;
}

TextCode parse_text_code(pugi::xml_node n, float& x, float& y) {
  TextCode code;
  // Whitespace is part of the run: OFD's TextCode is `xs:string`, which preserves it, and a run
  // written as " AI " has an advance for the leading and trailing space in `DeltaX`. Trimming it
  // would apply the space's advance to the first real character, shifting the whole run.
  code.text = decode_text_escapes(xml::text_exact(n));
  // 表 46: an X or a Y the code leaves out is the one the code before it carried -- a block of
  // text writes one code per row, each naming only the coordinate that moved. `x` and `y` are the
  // running values, so a read that finds nothing leaves them at the code before.
  read_real_attr(n, "X", x);
  read_real_attr(n, "Y", y);
  code.x = x;
  code.y = y;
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

// A `Glyphs` element is a whitespace-separated list of glyph indices. One token that is not an
// index makes the whole list unusable: a short list would shift every later glyph onto the wrong
// character, which is worse than falling back to the character map.
bool parse_glyph_list(std::string_view text, std::vector<std::uint16_t>& glyphs) {
  std::size_t index = 0;
  while (index < text.size()) {
    if (is_space(text[index]) || text[index] == ',') {
      ++index;
      continue;
    }
    std::size_t end = index;
    while (end < text.size() && !is_space(text[end]) && text[end] != ',') {
      ++end;
    }
    int value = 0;
    if (!parse_int(text.substr(index, end - index), value) || value < 0 || value > 0xFFFF) {
      return false;
    }
    glyphs.push_back(static_cast<std::uint16_t>(value));
    index = end;
  }
  return !glyphs.empty();
}

// One `ofd:CGTransform`, or false when it cannot be used. Tolerant like the rest of the parser: an
// entry whose attributes or glyph list cannot be read is dropped, and the characters it would have
// covered are drawn through the character map instead. 表 48 makes `CodeCount` and `GlyphCount`
// optional with a default of 1, and a `GlyphCount` that disagrees with the list it counts is a
// description of an error, so such an entry is dropped rather than trusted.
bool read_cg_transform(pugi::xml_node map, GlyphMap& entry) {
  int position = 0;
  const std::optional<std::string_view> position_attr = xml::attr(map, "CodePosition");
  if (!position_attr || !parse_int(*position_attr, position) || position < 0) {
    return false;
  }
  int count = 1;
  if (const std::optional<std::string_view> count_attr = xml::attr(map, "CodeCount");
      count_attr && (!parse_int(*count_attr, count) || count <= 0)) {
    return false;
  }
  entry.code_position = position;
  entry.code_count = count;
  for (const pugi::xml_node glyphs : xml::children(map, xml::kOfdNs, "Glyphs")) {
    if (!parse_glyph_list(xml::text_exact(glyphs), entry.glyphs)) {
      return false;
    }
  }
  if (entry.glyphs.empty()) {
    return false;
  }
  int glyph_count = static_cast<int>(entry.glyphs.size());
  if (const std::optional<std::string_view> glyph_attr = xml::attr(map, "GlyphCount");
      glyph_attr && (!parse_int(*glyph_attr, glyph_count) || glyph_count <= 0)) {
    return false;
  }
  return glyph_count == static_cast<int>(entry.glyphs.size());
}

TextObject parse_text_object(pugi::xml_node n, const ResourceSet& resources,
                             const DrawParamRes* inherited) {
  TextObject text;
  text.id = attr_string(n, "ID");
  text.font_id = attr_string(n, "Font");
  const std::optional<BBox> boundary = boundary_of(n);
  text.has_boundary = boundary.has_value();
  text.boundary = boundary.value_or(BBox{});
  read_real_attr(n, "Size", text.size_mm);
  const DrawParamRes* const draw_param = object_draw_param(n, resources, inherited);
  text.fill = text_fill(n, draw_param, resources);
  // CT_Text's two switches: filled unless `Fill="false"`, stroked only when `Stroke="true"`. The
  // pen's colour and width follow the same order a path's does -- the object's own, then the draw
  // parameter's, then the OFD default. 表45 gives text a different default from a path here: a
  // `StrokeColor` the document leaves out is transparent, so an object that asks to be stroked
  // and names no pen colour anywhere paints nothing rather than inventing one.
  text.fill_on = !paint_off(n, "Fill");
  text.stroke_on = attr_is_true(n, "Stroke");
  if (text.stroke_on) {
    if (const std::optional<Paint> own = read_paint(n, "StrokeColor")) {
      text.stroke = *own;
    } else if (const std::optional<Paint> inherited_pen_paint =
                   draw_param_paint(draw_param, resources, false)) {
      text.stroke = *inherited_pen_paint;
    } else {
      Paint transparent;
      transparent.color.alpha = 0.0f;
      text.stroke = transparent;
    }
  }
  // 表 34's pen: text strokes with the same cap, join, miter limit and dash pattern a path does.
  const PenStyle pen = read_pen(n, draw_param, resources);
  text.line_width_mm = pen.line_width_mm;
  text.cap = pen.cap;
  text.join = pen.join;
  text.miter_limit = pen.miter_limit;
  text.dash_offset_mm = pen.dash_offset_mm;
  text.dash_pattern = pen.dash_pattern;
  // CT_Text's own weight and slant. 600 is where weight stops being regular, which is the
  // usual reading of the 400-700 pairs OFD generators emit.
  int weight = 0;
  const std::optional<std::string_view> weight_attr = xml::attr(n, "Weight");
  if (weight_attr && parse_int(*weight_attr, weight) && weight >= 0 && weight <= 1000) {
    text.weight = weight;
  }
  text.italic = attr_is_true(n, "Italic");
  int direction = 0;
  if (const std::optional<std::string_view> read_attr = xml::attr(n, "ReadDirection");
      read_attr && parse_int(*read_attr, direction)) {
    // 表 47 spells the direction as the clockwise angle to the line the text runs along.
    // Generators also write 1 for the 90 case, which is read as what it plainly means.
    text.read_direction = direction == 1 || direction == 90   ? 90
                          : direction == 180                  ? 180
                          : direction == 270                  ? 270
                                                              : 0;
  }
  if (const std::optional<std::string_view> char_attr = xml::attr(n, "CharDirection");
      char_attr && parse_int(*char_attr, direction)) {
    // A quarter of a turn and its multiples are what the attribute means; anything else leaves
    // the characters upright rather than turning them by an angle no reader agrees on.
    text.char_direction = direction % 360 == 0   ? 0
                          : direction % 360 == 90  ? 90
                          : direction % 360 == 180 ? 180
                          : direction % 360 == 270 ? 270
                                                   : 0;
  }
  float hscale = 0.0f;
  const std::optional<std::string_view> hscale_attr = xml::attr(n, "HScale");
  if (hscale_attr && parse_real(*hscale_attr, hscale) && hscale > 0.0f &&
      hscale <= 8.0f) {
    text.hscale = hscale;
  }
  read_clips(n, resources, draw_param, text.clips);
  int alpha = 0;
  const std::optional<std::string_view> alpha_attr = xml::attr(n, "Alpha");
  if (alpha_attr && parse_int(*alpha_attr, alpha) && alpha >= 0 && alpha <= 255) {
    text.alpha = alpha;
  }
  text.ctm = ctm_of(n);
  // The object's children in document order: the schema groups each TextCode's `CGTransform`
  // entries immediately before that code, so the transforms read so far belong to the code that
  // follows them -- and a transform with no code after it belongs to no run and is dropped.
  std::vector<GlyphMap> pending;
  float x = 0.0f;
  float y = 0.0f;
  for (const pugi::xml_node child : n.children()) {
    if (child.type() != pugi::node_element || !xml::is_ofd_namespace(xml::ns_uri(child))) {
      continue;
    }
    const std::string_view local = xml::local_name(child);
    if (local == "CGTransform") {
      GlyphMap entry;
      if (read_cg_transform(child, entry)) {
        pending.push_back(std::move(entry));
      }
    } else if (local == "TextCode") {
      for (GlyphMap& entry : pending) {
        entry.code_index = static_cast<int>(text.codes.size());
        text.glyph_maps.push_back(std::move(entry));
      }
      pending.clear();
      text.codes.push_back(parse_text_code(child, x, y));
    }
  }
  return text;
}


PathObject parse_path_object(pugi::xml_node n, const ResourceSet& resources,
                             const DrawParamRes* inherited) {
  PathObject path;
  path.id = attr_string(n, "ID");
  const std::optional<BBox> path_boundary = boundary_of(n);
  path.has_boundary = path_boundary.has_value();
  path.boundary = path_boundary.value_or(BBox{});
  path.data = attr_string(n, "Data");
  if (path.data.empty()) {
    // OFD's own spelling of path data is the AbbreviatedData element; the Data attribute is
    // what some generators write instead. A path carrying both keeps the attribute.
    path.data = xml::text(xml::child(n, xml::kOfdNs, "AbbreviatedData"));
  }
  const DrawParamRes* const draw_param = object_draw_param(n, resources, inherited);
  // The pen's width and style: the object's own attribute covers the draw parameter's, and an
  // absent one takes the parameter's -- measured along its `Relative` chain -- before the OFD
  // default. 表34 states the override in exactly that direction.
  const PenStyle pen = read_pen(n, draw_param, resources);
  path.line_width_mm = pen.line_width_mm;
  path.cap = pen.cap;
  path.join = pen.join;
  path.miter_limit = pen.miter_limit;
  path.dash_offset_mm = pen.dash_offset_mm;
  int alpha = 0;
  if (const std::optional<std::string_view> alpha_attr = xml::attr(n, "Alpha");
      alpha_attr && parse_int(*alpha_attr, alpha) && alpha >= 0 && alpha <= 255) {
    path.alpha = alpha;
  }
  // The path's own colours come first; without one it takes the draw parameter's, which is how a
  // stamp writes one red for the whole impression. The stroke is inherited the way a pen is --
  // 表35 gives `Stroke` a default of true -- but the fill only when the path asks to be filled:
  // `Fill` defaults to false, so a `FillColor` an object carries without the flag is a colour the
  // file wrote and did not ask to show. Every sample the standard gives writes `Fill="true"` on
  // the shapes it fills, and the fill colour itself defaults to transparent.
  path.stroke = read_paint(n, "StrokeColor");
  if (!path.stroke) {
    path.stroke = draw_param_paint(draw_param, resources, false);
  }
  if (paint_off(n, "Stroke")) {
    path.stroke.reset();
  }
  if (attr_is_true(n, "Fill")) {
    path.fill = read_paint(n, "FillColor");
    if (!path.fill) {
      path.fill = draw_param_paint(draw_param, resources, true);
    }
  }
  // A path with no colour at all is still visible in every reader: 表35 gives `Stroke` a default of
  // true and its colour a default of black, so the path is drawn with the default ink. Real
  // e-invoices lean on this -- the circled symbol before a capital amount is one such path -- and
  // dropping it silently leaves a gap in the line. `Stroke="false"` still wins, and a path that
  // carries a paint of its own is drawn in that paint rather than in a pen nobody named: the
  // colours a document writes are the pens it asked for, and a fill colour alone is not one.
  if (!path.stroke && !path.fill && !paint_off(n, "Stroke")) {
    path.stroke = Paint{};
  }
  path.dash_pattern = attr_string(n, "DashPattern");
  if (path.dash_pattern.empty()) {
    if (const std::optional<std::string> inherited_pattern =
            inherited_pen(draw_param, resources, &DrawParamRes::dash_pattern)) {
      path.dash_pattern = *inherited_pattern;
    }
  }
  // `Rule` chooses the fill rule; `NonZero` is the default and `Even-Odd` the other value.
  const std::optional<std::string_view> rule = xml::attr(n, "Rule");
  path.even_odd = rule && (ascii_iequals(*rule, "Even-Odd") || ascii_iequals(*rule, "EvenOdd"));
  read_clips(n, resources, draw_param, path.clips);
  path.ctm = ctm_of(n);
  return path;
}

ImageObject parse_image_object(pugi::xml_node n, const ResourceSet& resources) {
  ImageObject image;
  image.id = attr_string(n, "ID");
  image.resource_id = attr_string(n, "ResourceID");
  image.mask_id = attr_string(n, "ImageMask");
  const std::optional<BBox> image_boundary = boundary_of(n);
  image.has_boundary = image_boundary.has_value();
  image.boundary = image_boundary.value_or(BBox{});
  int alpha = 0;
  if (const std::optional<std::string_view> alpha_attr = xml::attr(n, "Alpha");
      alpha_attr && parse_int(*alpha_attr, alpha) && alpha >= 0 && alpha <= 255) {
    image.alpha = alpha;
  }
  image.ctm = ctm_of(n);
  read_clips(n, resources, nullptr, image.clips);
  return image;
}

// Element names that carry page content. `CompositeObject` is on the list because it is an
// object, not a container: its children belong to it, and walking into it from the layer walk
// would pull them out of the group that places and clips them.
bool is_content_object(std::string_view local) {
  return local == "TextObject" || local == "PathObject" || local == "ImageObject" ||
         local == "CompositeObject";
}

// How many nested containers the layer walk descends through. The bound exists because
// pugixml's parser has no depth limit (see xml.cpp), so a document of ~8k nested wrappers
// would otherwise recurse once per wrapper; 64 is far beyond any real page, where a page
// block rarely sits more than two levels below `ofd:Content`.
constexpr int kMaxContainerDepth = 64;

// One `ofd:CompositeObject`: a group with its own Boundary, CTM and Clips, whose content is the
// objects written inside it. The standard keeps that content in a vector-image resource instead
// (第 13 章), but the documents in the wild -- and both samples here -- write the objects inline,
// so that is what is read; a composite naming only a `ResourceID` therefore draws nothing.
CompositeObject parse_composite_object(pugi::xml_node n, const DrawParamRes* inherited,
                                       const ResourceSet& resources, int depth);

// Collects the objects under one container -- a layer, a `ofd:PageBlock` inside one, or a
// composite -- into `objects`, in document order. CT_Layer extends CT_PageBlock, so a block inside
// a layer holds the layer's own objects and the walk descends into it: a generator that groups a
// page's content in blocks would otherwise show nothing. An object type this viewer does not
// implement is skipped without disturbing its siblings.
void collect_objects(pugi::xml_node parent, std::vector<ContentObject>& objects,
                     const DrawParamRes* inherited, const ResourceSet& resources, int depth) {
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
        collect_objects(child, objects, inherited, resources, depth + 1);
      }
      continue;
    }
    if (local == "TextObject") {
      objects.emplace_back(parse_text_object(child, resources, inherited));
    } else if (local == "PathObject") {
      objects.emplace_back(parse_path_object(child, resources, inherited));
    } else if (local == "ImageObject") {
      objects.emplace_back(parse_image_object(child, resources));
    } else if (local == "CompositeObject") {
      objects.emplace_back(std::make_shared<CompositeObject>(
          parse_composite_object(child, inherited, resources, depth + 1)));
    }
  }
}

CompositeObject parse_composite_object(pugi::xml_node n, const DrawParamRes* inherited,
                                       const ResourceSet& resources, int depth) {
  CompositeObject composite;
  composite.id = attr_string(n, "ID");
  const std::optional<BBox> boundary = boundary_of(n);
  composite.has_boundary = boundary.has_value();
  composite.boundary = boundary.value_or(BBox{});
  composite.ctm = ctm_of(n);
  read_clips(n, resources, inherited, composite.clips);
  // A composite's own `DrawParam` is what its children inherit, the way a layer's is.
  const DrawParamRes* const child_inherited = object_draw_param(n, resources, inherited);
  if (depth < kMaxContainerDepth) {
    collect_objects(n, composite.objects, child_inherited, resources, depth + 1);
  }
  return composite;
}

// Collects one `ofd:Layer` and its objects.
void collect_layer(pugi::xml_node layer_node, std::optional<BBox> clip,
                   const ResourceSet& resources, PageContent& content) {
  Layer layer;
  layer.clip = std::move(clip);
  // `Type`: Background and Foreground are separate slots of the page, Body the default. `Custom`
  // has no order of its own in the schema, so it paints where a Body layer would, in document
  // order among them.
  {
    const std::string type = attr_string(layer_node, "Type");
    if (ascii_iequals(type, "Background")) {
      layer.order = PaintOrder::Background;
    } else if (ascii_iequals(type, "Foreground")) {
      layer.order = PaintOrder::Foreground;
    }
  }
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
  collect_objects(layer_node, layer.objects, inherited, resources, 0);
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

// The page's `ofd:Template` references, in document order. `ZOrder` names the slot the template
// paints in: Background by default, Body under the body layers, Foreground over everything. A
// reference with no TemplateID names no template and is dropped.
void read_templates(pugi::xml_node page_node, PageContent& content) {
  for (const pugi::xml_node node : xml::children(page_node, xml::kOfdNs, "Template")) {
    TemplateRef ref;
    ref.id = attr_string(node, "TemplateID");
    if (ref.id.empty()) {
      continue;
    }
    const std::optional<std::string_view> order = xml::attr(node, "ZOrder");
    if (order && ascii_iequals(*order, "Foreground")) {
      ref.order = PaintOrder::Foreground;
    } else if (order && ascii_iequals(*order, "Body")) {
      ref.order = PaintOrder::Body;
    }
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
