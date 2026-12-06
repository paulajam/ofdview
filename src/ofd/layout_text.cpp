#include "ofd/layout_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/color.hpp"
#include "ofd/display_list.hpp"
#include "ofd/paint.hpp"
#include "ofd/schema/page.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"

namespace ofd {
namespace {

// One `ofd:TextCode` as the layout draws it: the text with 表 45's escapes decoded, the origin the
// code carries -- or the one the code before it left, which is what an absent `X` or `Y` means --
// and the advances as written. Both lists may be shorter than the text or empty; the run pads them
// from font metrics.
struct DecodedCode {
  std::string text;
  float x{0};
  float y{0};
  std::vector<float> delta_x_mm;
  std::vector<float> delta_y_mm;
};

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

// 表 46: an X or a Y a code leaves out is the one the code before it carried.
std::vector<DecodedCode> decoded_codes(const schema::CT_Text& text) {
  std::vector<DecodedCode> codes;
  codes.reserve(text.codes.size());
  float x = 0.0f;
  float y = 0.0f;
  for (const schema::CT_TextCode& code : text.codes) {
    if (code.x) {
      x = *code.x;
    }
    if (code.y) {
      y = *code.y;
    }
    DecodedCode out;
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
  return codes;
}

// A quarter of a turn and its multiples are what `CharDirection` means; anything else leaves the
// characters upright rather than turning them by an angle no reader agrees on.
int char_direction_of(int value) {
  const int turned = value % 360;
  return turned == 90 ? 90 : turned == 180 ? 180 : turned == 270 ? 270 : 0;
}

// Counts UTF-8 characters: every byte that is not a continuation byte (10xxxxxx) starts
// one. The byte count would be wrong by the width of the script -- three for a CJK page,
// two for Latin-1 accents -- and would space those runs that much too wide. The count is
// exact only for well-formed UTF-8, which upstream XML parsing guarantees: a stray
// continuation byte would be merged with the character before it.
// The byte range of each character, in order: one entry per character `utf8_length` counted, so a
// caller can hand one character of a run to a renderer on its own.
std::vector<std::pair<std::size_t, std::size_t>> utf8_spans(std::string_view text) {
  std::vector<std::pair<std::size_t, std::size_t>> spans;
  std::size_t index = 0;
  while (index < text.size()) {
    const unsigned char lead = static_cast<unsigned char>(text[index]);
    std::size_t length = 1;
    if ((lead & 0xE0u) == 0xC0u) {
      length = 2;
    } else if ((lead & 0xF0u) == 0xE0u) {
      length = 3;
    } else if ((lead & 0xF8u) == 0xF0u) {
      length = 4;
    }
    if (index + length > text.size()) {
      length = 1;
    }
    spans.emplace_back(index, index + length);
    index += length;
  }
  return spans;
}

// The first `count` characters of `text`, as the bytes that spell them.
std::string first_characters(std::string_view text, std::size_t count) {
  if (count == 0) {
    return std::string{};
  }
  const std::vector<std::pair<std::size_t, std::size_t>> spans = utf8_spans(text);
  if (count >= spans.size()) {
    return std::string(text);
  }
  return std::string(text.substr(0, spans[count - 1].second));
}

std::size_t utf8_length(std::string_view text) {
  std::size_t characters = 0;
  for (const char byte : text) {
    if ((static_cast<unsigned char>(byte) & 0xC0u) != 0x80u) {
      ++characters;
    }
  }
  return characters;
}

// The part of the object's CTM that a text run's origin and size do not already express:
// dividing the linear part by the uniform scale the size was scaled by leaves the rotation
// or shear, and the identity when the CTM only translates and scales.
void write_residual_transform(const Matrix& m, float scale, float out[6]) {
  out[0] = 1;
  out[1] = 0;
  out[2] = 0;
  out[3] = 1;
  out[4] = 0;
  out[5] = 0;
  if (scale > 0) {
    out[0] = m.a / scale;
    out[1] = m.b / scale;
    out[2] = m.c / scale;
    out[3] = m.d / scale;
  }
}

// The object's colour with OFD's 0-255 Alpha attribute multiplied into the colour's own
// opacity; to_bgra() clamps the product once it is known.
std::uint32_t text_color(const Paint& fill, int alpha) {
  Color color = fill.color;
  color.alpha *= static_cast<float>(alpha) / 255.0f;
  return to_bgra(color);
}

// Per-character advances in DIP. DeltaX may be absent altogether -- then the vector stays
// empty and the renderer measures every character -- or short, in which case the characters it
// does not reach are marked with a value no rasteriser draws: the renderer measures those, while
// a `0` the document did write is kept, because that is a glyph placed on top of the one before
// it. A list longer than the text is cut to the characters it can apply to. Either way the length
// is the character count, never the byte count. DeltaX is measured in the text object's own
// millimetre space, so the same `scale` that sizes the em scales the advances; leaving it out
// would draw a scaled run at its original spacing.
// 表 46 gives `DeltaX` no default: the list is the only thing that moves the pen. A character the
// document wrote no advance for does not move it, so the run carries one explicit value per
// character -- the written ones as written, the rest zero -- and nothing is measured in.
std::vector<float> advances(const DecodedCode& code, float scale, std::size_t length) {
  std::vector<float> result(length, 0.0f);
  if (code.delta_x_mm.empty()) {
    return result;
  }
  // 表 46: the list is one advance per character, and where it stops its last value carries on --
  // a code written with a single `DeltaX` gives every character that one advance.
  const std::size_t last = code.delta_x_mm.size() - 1;
  for (std::size_t i = 0; i < result.size(); ++i) {
    result[i] = mm_to_dip(code.delta_x_mm[std::min(i, last)] * scale);
  }
  return result;
}

// Per-character vertical offsets in DIP, from the OFD `DeltaY` advances: character i sits
// the sum of the advances before it below the run origin, so one code can set the rows of a
// block. DeltaY may be absent -- the vector stays empty -- or short, in which case the
// characters after it keep the last row that was reached; a list longer than the text is
// cut to the characters it can apply to. Like DeltaX it is measured in the object's own
// millimetre space, so the same `scale` converts it.
std::vector<float> rises(const DecodedCode& code, float scale, std::size_t length) {
  if (code.delta_y_mm.empty()) {
    return {};
  }
  std::vector<float> result(length, 0.0f);
  // 表 46, as for `DeltaX`: one step per row, and the last written one carries the rows past the
  // end of the list.
  const std::size_t last = code.delta_y_mm.size() - 1;
  float advance_mm = 0.0f;
  for (std::size_t i = 1; i < result.size(); ++i) {
    advance_mm += code.delta_y_mm[std::min(i - 1, last)];
    result[i] = mm_to_dip(advance_mm * scale);
  }
  return result;
}

// What one TextCode's `CGTransform` entries name: the glyphs to draw, and per glyph the character
// it draws.
struct GlyphRunMap {
  std::vector<std::uint16_t> glyphs;
  std::vector<std::size_t> at;
  // How many of the code's characters the entries cover, counted from its first: the run draws those
  // and stops there. 0 when no entry could be read, which leaves the whole code to the font.
  std::size_t characters{0};
};

// The glyphs `transforms` give the leading characters of TextCode `code_index`, or nothing when the
// entries do not start at the code's first character or do not meet each other there. 表 48 counts
// `CodePosition` from the code's own first character.
//
// The entries need not reach the end of the code. A protected document writes its text layer longer
// than the glyphs it names -- scrambled, or masked with `*` -- and the glyphs are what the page
// shows, drawn by index out of a font whose `cmap` is gone. So a range that covers the beginning of
// the code is the run's whole length, and the characters past it are not drawn; a range that starts
// past the first character names nothing for the characters before it and is no length at all, so
// that code goes to the font's character map as it is spelled.
GlyphRunMap glyph_ids_for(const std::vector<schema::CT_CGTransform>& transforms, int code_index,
                          std::size_t length) {
  GlyphRunMap result;
  if (length == 0) {
    return result;
  }
  struct Entry {
    std::size_t position;
    std::size_t count;
    const schema::CT_CGTransform* transform;
  };
  std::vector<Entry> entries;
  for (const schema::CT_CGTransform& transform : transforms) {
    if (transform.code_index != code_index || transform.code_count <= 0 ||
        transform.glyphs.empty()) {
      continue;
    }
    const std::size_t position = static_cast<std::size_t>(transform.code_position);
    const std::size_t count = static_cast<std::size_t>(transform.code_count);
    if (position >= length || count > length - position) {
      continue;
    }
    entries.push_back(Entry{position, count, &transform});
  }
  std::sort(entries.begin(), entries.end(),
            [](const Entry& a, const Entry& b) { return a.position < b.position; });
  std::size_t covered = 0;
  for (const Entry& entry : entries) {
    // A gap or an overlap: a range that does not start where the one before it ended leaves the
    // document's own reading of the code in doubt, so the character map draws it instead.
    if (entry.position != covered) {
      return result;
    }
    covered += entry.count;
  }
  if (covered == 0) {
    return result;
  }
  result.characters = covered;
  for (const Entry& entry : entries) {
    const std::size_t glyph_count = entry.transform->glyphs.size();
    for (std::size_t glyph = 0; glyph < glyph_count; ++glyph) {
      result.glyphs.push_back(entry.transform->glyphs[glyph]);
      // 11.4.2-11.4.5 in one rule: glyph g draws the character its share of the range starts at.
      // One character made of two glyphs puts both at that character, four characters drawn as two
      // glyphs split the range in two, and the groups are monotone -- so every character keeps its
      // advance and the run stays as wide as the document laid it out.
      result.at.push_back(entry.position + (glyph * entry.count) / glyph_count);
    }
  }
  return result;
}

// `CharDirection`: a quarter turn (or half, or three quarters) of every character about its own
// origin, counter-clockwise in the matrix's own terms and clockwise on the page, because the page's
// y axis points down. A run's transform applies to all of its glyphs at once, so a character that
// lies on its side is drawn as a run of its own -- one character per item -- placed where the
// code's advances and rows put it.
void turn_residual(const int turn, float transform[6]) {
  const float a = transform[0];
  const float b = transform[1];
  const float c = transform[2];
  const float d = transform[3];
  switch (turn) {
    case 90:
      transform[0] = c;
      transform[1] = d;
      transform[2] = -a;
      transform[3] = -b;
      break;
    case 180:
      transform[0] = -a;
      transform[1] = -b;
      transform[2] = -c;
      transform[3] = -d;
      break;
    case 270:
      transform[0] = -c;
      transform[1] = -d;
      transform[2] = a;
      transform[3] = b;
      break;
    default:
      break;
  }
}

// One run per character, each turned on its place. A run whose characters cannot be placed --
// advances the font has to measure, and no rows -- keeps its characters and hands the turn to the
// renderer, which knows where each glyph starts because it measures them as it draws.
void append_turned_runs(const GlyphRunItem& run, int turn, DisplayList& list) {
  const std::vector<std::pair<std::size_t, std::size_t>> spans = utf8_spans(run.utf8);
  const bool placed_sideways = run.advances_are_absolute;
  const bool placed_downwards = !run.offsets_y_dip.empty();
  if (spans.empty()) {
    list.items.push_back(run);
    return;
  }
  if (!placed_sideways && !placed_downwards) {
    GlyphRunItem whole = run;
    whole.turn = turn;
    list.items.push_back(std::move(whole));
    return;
  }
  float along = 0.0f;
  for (std::size_t index = 0; index < spans.size(); ++index) {
    GlyphRunItem one = run;
    one.utf8 = std::string(run.utf8.substr(spans[index].first, spans[index].second -
                                                                     spans[index].first));
    // Only a run whose glyphs are one per character can be cut into runs of one: a ligature's glyph
    // belongs to characters this split would separate.
    if (run.glyph_ids.size() == spans.size() && run.glyph_at.empty()) {
      one.glyph_ids.assign(1, run.glyph_ids[index]);
    } else {
      one.glyph_ids.clear();
    }
    // The character is drawn where it sits, so the run carries no advances of its own.
    one.advances_dip.clear();
    one.advances_are_absolute = true;
    one.offsets_y_dip.clear();
    one.origin_x = run.origin_x + along;
    one.origin_y = run.origin_y +
                   (index < run.offsets_y_dip.size() ? run.offsets_y_dip[index] : 0.0f);
    // A quarter turn puts the glyph on its side, and its box has to go into the row; half a turn
    // leaves the box straddling the baseline, so it is placed like upright text.
    one.sideways = turn == 90 || turn == 270;
    turn_residual(turn, one.transform);
    // A character the document left unmeasured has no advance to carry the next one, so the run
    // keeps stacking; a 0 is the same thing here, and both stay where the code put them.
    if (index < run.advances_dip.size() && std::isfinite(run.advances_dip[index])) {
      along += run.advances_dip[index];
    }
    list.items.push_back(std::move(one));
  }
}

// What every TextCode of one object shares, computed once before the loop: the resolved font, the
// paints, the size and pen the object is drawn at, how its pen moves, and the object and frame the
// per-code body reads its own coordinates, weight and glyph map from.
struct TextShared {
  const schema::CT_Text& text;
  const Frame& frame;
  const ResolvedPen& pen;
  ResolvedFont font;
  std::uint32_t color;
  int gradient;
  int stroke_gradient;
  std::uint32_t stroke_color;
  Matrix ctm;
  float scale;
  float size_dip;
  float hscale;
  int turn;
  bool fill_on;
  bool stroke_on;
};

// One TextCode as the run(s) it paints, appended to `list`. The names the body below uses are read
// back off `shared` first, so that the per-code body is the one the object-wide loop held, unchanged.
void paint_code(const DecodedCode& code, const TextShared& shared, int code_index,
                DisplayList& list) {
  const schema::CT_Text& text = shared.text;
  const Frame& frame = shared.frame;
  const ResolvedPen& pen = shared.pen;
  const ResolvedFont& font = shared.font;
  const std::uint32_t color = shared.color;
  const int gradient = shared.gradient;
  const std::uint32_t stroke_color = shared.stroke_color;
  const int stroke_gradient = shared.stroke_gradient;
  const Matrix& ctm = shared.ctm;
  const float scale = shared.scale;
  const float size_dip = shared.size_dip;
  const int turn = shared.turn;

  const std::size_t code_length = utf8_length(code.text);
  // 表 48's range decides how much of the code is drawn: a document can write a text layer longer
  // than the glyphs it names, and the run is as long as the range.
  const GlyphRunMap glyphs = glyph_ids_for(text.transforms, code_index, code_length);
  const std::size_t drawn = glyphs.characters > 0 ? glyphs.characters : code_length;
  GlyphRunItem run;
  run.font_family = font.family;
  run.embedded_font = font.embedded_font;
  run.serif = font.serif;
  run.fixed_width = font.fixed_width;
  // CT_Text's `Weight` and `Italic` ask for the bold or slanted face, and so does a font
  // resource that names one. 600 is where a weight stops being regular.
  run.bold = text.weight >= 600 || font.bold;
  run.italic = text.italic || font.italic;
  // The whole 100..900 range travels: DirectWrite matches the nearest face the family has, so a
  // light title stays light instead of being rounded to the regular one. A font resource that is
  // itself the bold face asks for at least the bold weight.
  run.weight = font.bold ? (std::max)(text.weight, 700) : text.weight;
  run.size_dip = size_dip;
  run.hscale = shared.hscale;
  run.utf8 = drawn == code_length ? code.text : first_characters(code.text, drawn);
  run.glyph_ids = glyphs.glyphs;
  // Where a glyph draws a character of its own -- the common case -- there is nothing to say;
  // only a ligature or a decomposed character needs the glyph-to-character map.
  bool one_to_one = glyphs.glyphs.size() == drawn;
  for (std::size_t glyph = 0; one_to_one && glyph < glyphs.at.size(); ++glyph) {
    one_to_one = glyphs.at[glyph] == glyph;
  }
  if (!one_to_one) {
    run.glyph_at = glyphs.at;
  }
  run.advances_dip = advances(code, scale, drawn);
  // Every advance in the list is the document's own, so the run can be placed character by
  // character without asking the face where each glyph starts.
  run.advances_are_absolute = true;
  run.offsets_y_dip = rises(code, scale, drawn);
  // A text code's X/Y are the object's own coordinates, so the CTM maps them into the page's
  // and the Boundary origin then places the object: page = Boundary + CTM(code). Applying the
  // CTM to the Boundary as well would rotate the placement and throw a seal's curved text off
  // its circle.
  const float local_x = text.boundary.x + transform_x(ctm, code.x, code.y);
  const float local_y = text.boundary.y + transform_y(ctm, code.x, code.y);
  run.origin_x = mm_to_dip(transform_x(frame, local_x, local_y));
  run.origin_y = mm_to_dip(transform_y(frame, local_x, local_y));
  run.color_bgra = color;
  run.gradient = gradient;
  run.fill_text = shared.fill_on;
  run.stroke_text = shared.stroke_on;
  run.stroke_bgra = stroke_color;
  run.stroke_gradient = stroke_gradient;
  run.stroke_width_dip = mm_to_dip(pen.line_width_mm * scale);
  // 表 34's pen, in the run's own page DIP: the dash lengths follow the same `scale` the width
  // did, so the dashes stay as long relative to the outline as the document wrote them.
  run.dash = dash_lengths(pen.dash_mm);
  for (float& length : run.dash) {
    length *= scale;
  }
  run.dash_offset_dip = mm_to_dip(pen.dash_offset_mm * scale);
  run.cap = pen.cap;
  run.join = pen.join;
  run.miter_limit = pen.miter_limit;
  // What the origin and the size do not already express is the turn the run is drawn under: its
  // own CTM's, composed with the container's, over the one scale both were applied at.
  write_residual_transform(compose(frame, ctm), scale, run.transform);
  if (turn == 0) {
    list.items.push_back(std::move(run));
  } else {
    append_turned_runs(run, turn, list);
  }
}

}  // namespace

void add_text_runs(const schema::CT_Text& text, const TextNorm& norm, const ResolvedPen& pen,
                   FontStore& fonts, DisplayList& list, const Frame& frame) {
  const ResolvedFont font = fonts.resolve(text);
  // 表 45: text is filled and not stroked unless the document says otherwise. A colour the object
  // writes is the paint; failing that the draw parameter's; failing that the black ink of the
  // standard's default -- and for the stroke, the same black at no opacity, which is what a
  // `Stroke="true"` object whose pen names no colour has always been handed.
  const bool fill_on = text.fill.value_or(true);
  // The pen needs a width to draw a line: `LineWidth` is its own size, and a zero or damaged
  // negative pen draws nothing in either rasteriser -- so the run carries no stroke at all.
  const bool stroke_on = text.stroke.value_or(false) && pen.line_width_mm > 0.0f;
  const Paint fill = pen.fill.value_or(Paint{});
  const Paint stroke = pen.stroke.value_or(Paint{Color{Color::Kind::Rgb, {0, 0, 0, 0}, 0.0f}});
  const std::uint32_t color = text_color(fill, text.alpha);
  // One ramp per object, however many codes it sets: every run of the object paints the same
  // gradient.
  const int gradient =
      append_paint(list, fill, text.boundary, static_cast<float>(text.alpha) / 255.0f, frame);
  // The pen is a paint of its own: a hollow title's outline is one more ramp in the same list, and
  // its colour stands in for it when it is solid.
  const int stroke_gradient =
      stroke_on ? append_paint(list, stroke, text.boundary,
                               static_cast<float>(text.alpha) / 255.0f, frame)
                : -1;
  const std::uint32_t stroke_color = stroke_on ? paint_word(stroke, text.alpha) : 0xFF000000u;

  Matrix ctm;  // identity unless the object carries one
  if (text.ctm) {
    ctm = *text.ctm;
  }
  // The uniform scale the run's own millimetre space is drawn at -- its own CTM's, times whatever
  // the container it sits in applies -- is what the em size and every DeltaX advance follow.
  const float scale = ctm_scale(ctm) * ctm_scale(frame);
  const float size_dip = mm_to_dip(norm.size * scale);

  // `ReadDirection` (表 47): 90 and 270 run the characters down and up the page, one a row;
  // 180 walks the pen leftwards. `CharDirection` then turns each character on its row.
  const int turn = norm.char_direction;

  // Designated, not positional: three references, three `std::uint32_t` and several `float` fields
  // side by side would let a swap compile silently.
  const TextShared shared{
      .text = text,
      .frame = frame,
      .pen = pen,
      .font = font,
      .color = color,
      .gradient = gradient,
      .stroke_gradient = stroke_gradient,
      .stroke_color = stroke_color,
      .ctm = ctm,
      .scale = scale,
      .size_dip = size_dip,
      .hscale = norm.hscale,
      .turn = turn,
      .fill_on = fill_on,
      .stroke_on = stroke_on,
  };

  // Each code answers to the `CGTransform` entries the schema groups before it, whose positions
  // count from that code's own first character (表 48).
  const std::vector<DecodedCode> codes = decoded_codes(text);
  int code_index = 0;
  for (const DecodedCode& code : codes) {
    paint_code(code, shared, code_index, list);
    ++code_index;
  }
}

// One text object as the page draws it: the standard's own size, scale and directions, and the pen
// it strokes with, resolved against the draw parameter the object or its layer names.
void PagePainter::paint_text(const schema::TextObject& text, const Frame& frame,
                             const DrawParamRes* inherited) {
  const ResolvedPen pen =
      resolved_pen(text, text.stroke_color, text.fill_color, inherited, in_.res);
  // 表 45: a text object that names no `Size` is drawn at the standard's 3.5 mm; `HScale` is a
  // horizontal squeeze in (0, 8], anything else no squeeze at all; and `CharDirection` is the
  // quarter of a turn 表 47 defines. `ReadDirection` orders the deltas a document writes (a 90 or
  // 270 column is a `DeltaY` list, and reading it upwards is a negative one): without them the
  // layout has no step to apply and synthesises none.
  const TextNorm norm{
      text.size > 0.0f ? text.size : 3.5f,
      text.hscale > 0.0f && text.hscale <= 8.0f ? text.hscale : 1.0f,
      char_direction_of(text.char_direction),
  };
  add_text_runs(text, norm, pen, fonts_, list_, frame);
}

}  // namespace ofd
