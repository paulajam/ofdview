#include "ofd/layout_internal.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "ofd/color.hpp"
#include "ofd/content.hpp"
#include "ofd/display_list.hpp"
#include "ofd/paint.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"

namespace ofd {
namespace {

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
std::uint32_t text_color(const TextObject& text) {
  Color color = text.fill.color;
  color.alpha *= static_cast<float>(text.alpha) / 255.0f;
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
std::vector<float> advances(const TextCode& code, float scale) {
  if (code.delta_x_mm.empty()) {
    return {};
  }
  std::vector<float> result(utf8_length(code.text), std::numeric_limits<float>::quiet_NaN());
  const std::size_t given = std::min(result.size(), code.delta_x_mm.size());
  for (std::size_t i = 0; i < given; ++i) {
    result[i] = mm_to_dip(code.delta_x_mm[i] * scale);
  }
  return result;
}

// Per-character vertical offsets in DIP, from the OFD `DeltaY` advances: character i sits
// the sum of the advances before it below the run origin, so one code can set the rows of a
// block. DeltaY may be absent -- the vector stays empty -- or short, in which case the
// characters after it keep the last row that was reached; a list longer than the text is
// cut to the characters it can apply to. Like DeltaX it is measured in the object's own
// millimetre space, so the same `scale` converts it.
std::vector<float> rises(const TextCode& code, float scale) {
  if (code.delta_y_mm.empty()) {
    return {};
  }
  std::vector<float> result(utf8_length(code.text), 0.0f);
  float advance_mm = 0.0f;
  for (std::size_t i = 1; i < result.size(); ++i) {
    if (i - 1 < code.delta_y_mm.size()) {
      advance_mm += code.delta_y_mm[i - 1];
    }
    result[i] = mm_to_dip(advance_mm * scale);
  }
  return result;
}

// What one TextCode's `CGTransform` entries name: the glyphs to draw, and per glyph the character
// it draws.
struct GlyphRunMap {
  std::vector<std::uint16_t> glyphs;
  std::vector<std::size_t> at;
};

// The glyphs `maps` give the `length` characters of TextCode `code_index`, or nothing when the
// entries do not cover those characters exactly once. 表 48 counts `CodePosition` from the code's
// own first character, and a code drawn by index needs one glyph for every character it has: a
// range that stops in the middle of the code, or one that starts past it, cannot be mixed with
// characters the font has to map, because the two would have to share one advance list and one face.
GlyphRunMap glyph_ids_for(const std::vector<GlyphMap>& maps, int code_index,
                          std::size_t length) {
  GlyphRunMap result;
  if (length == 0) {
    return result;
  }
  struct Entry {
    std::size_t position;
    std::size_t count;
    const GlyphMap* map;
  };
  std::vector<Entry> entries;
  for (const GlyphMap& map : maps) {
    if (map.code_index != code_index || map.code_count <= 0 || map.glyphs.empty()) {
      continue;
    }
    const std::size_t position = static_cast<std::size_t>(map.code_position);
    const std::size_t count = static_cast<std::size_t>(map.code_count);
    if (position >= length || count > length - position) {
      continue;
    }
    entries.push_back(Entry{position, count, &map});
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
  if (covered != length) {
    return result;
  }
  for (const Entry& entry : entries) {
    const std::size_t glyph_count = entry.map->glyphs.size();
    for (std::size_t glyph = 0; glyph < glyph_count; ++glyph) {
      result.glyphs.push_back(entry.map->glyphs[glyph]);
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

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

// What every TextCode of one object shares, computed once before the loop: the resolved font, the
// paints, the size and pen the object is drawn at, how its pen moves, and the object and frame the
// per-code body reads its own coordinates, weight and glyph map from.
struct TextShared {
  const TextObject& text;
  const Frame& frame;
  ResolvedFont font;
  std::uint32_t color;
  int gradient;
  int stroke_gradient;
  std::uint32_t stroke_color;
  Matrix ctm;
  float scale;
  float size_dip;
  float row_step;
  bool vertical;
  int turn;
  int read_direction;
};

// One TextCode as the run(s) it paints, appended to `list`. The names the body below uses are read
// back off `shared` first, so that the per-code body is the one the object-wide loop held, unchanged.
void paint_code(const TextCode& code, const TextShared& shared, int code_index,
                DisplayList& list) {
  const TextObject& text = shared.text;
  const Frame& frame = shared.frame;
  const ResolvedFont& font = shared.font;
  const std::uint32_t color = shared.color;
  const int gradient = shared.gradient;
  const std::uint32_t stroke_color = shared.stroke_color;
  const int stroke_gradient = shared.stroke_gradient;
  const Matrix& ctm = shared.ctm;
  const float scale = shared.scale;
  const float size_dip = shared.size_dip;
  const float row_step = shared.row_step;
  const bool vertical = shared.vertical;
  const int turn = shared.turn;
  const int read_direction = shared.read_direction;

  const std::size_t code_length = utf8_length(code.text);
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
  run.hscale = text.hscale;
  run.utf8 = code.text;
  const GlyphRunMap glyphs = glyph_ids_for(text.glyph_maps, code_index, code_length);
  run.glyph_ids = glyphs.glyphs;
  // Where a glyph draws a character of its own -- the common case -- there is nothing to say;
  // only a ligature or a decomposed character needs the glyph-to-character map.
  bool one_to_one = glyphs.glyphs.size() == code_length;
  for (std::size_t glyph = 0; one_to_one && glyph < glyphs.at.size(); ++glyph) {
    one_to_one = glyphs.at[glyph] == glyph;
  }
  if (!one_to_one) {
    run.glyph_at = glyphs.at;
  }
  run.advances_dip = advances(code, scale);
  // A TextCode that carries DeltaY and no DeltaX is a vertical column label: its
  // characters each sit on their own row (the offsets below) and must not advance to the
  // right, so the empty advance list becomes an explicit all-zero one. An object that says
  // `ReadDirection="1"` is the same thing without the deltas: its rows are one size apart.
  if ((!code.delta_y_mm.empty() || vertical) && run.advances_dip.empty()) {
    run.advances_dip.assign(code_length, 0.0f);
    run.advances_are_absolute = true;
  }
  run.offsets_y_dip = rises(code, scale);
  if (vertical && run.offsets_y_dip.empty() && code_length > 0) {
    run.offsets_y_dip.assign(code_length, 0.0f);
    for (std::size_t row = 1; row < code_length; ++row) {
      run.offsets_y_dip[row] = row_step * static_cast<float>(row);
    }
  }
  // 180 reads right to left, so the pen walks leftwards. A document that writes `DeltaX` says
  // where each character goes itself; one that leaves the advances to the reader gets a step of
  // one em to the left, the same size a `DeltaY` column steps with.
  if (read_direction == 180 && run.advances_dip.empty() && code_length > 0) {
    run.advances_dip.assign(code_length, -size_dip);
    run.advances_are_absolute = true;
  }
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
  run.fill_text = text.fill_on;
  run.stroke_text = text.stroke_on;
  run.stroke_bgra = stroke_color;
  run.stroke_gradient = stroke_gradient;
  run.stroke_width_dip = mm_to_dip(text.line_width_mm * scale);
  // 表 34's pen, in the run's own page DIP: the dash lengths follow the same `scale` the width
  // did, so the dashes stay as long relative to the outline as the document wrote them.
  run.dash = dash_lengths(text.dash_pattern);
  for (float& length : run.dash) {
    length *= scale;
  }
  run.dash_offset_dip = mm_to_dip(text.dash_offset_mm * scale);
  run.cap = text.cap;
  run.join = text.join;
  run.miter_limit = text.miter_limit;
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

// The same product for a paint an object strokes or fills with, and for an image's opacity.
// `Alpha` belongs to the graphic unit, not to the colour: 表34 gives every unit the attribute.
std::uint32_t paint_word(const Paint& paint, int alpha) {
  Color color = paint.color;
  color.alpha *= static_cast<float>(alpha) / 255.0f;
  return to_bgra(color);
}

float object_opacity(int alpha) {
  return std::clamp(static_cast<float>(alpha) / 255.0f, 0.0f, 1.0f);
}

// `DashPattern` is a whitespace-separated list of dash and gap lengths in millimetres; the
// display list holds DIP. A token that is not a number is skipped, so a damaged list still
// dashes the stroke with the lengths that parsed, and an empty result means a solid
// stroke.
std::vector<float> dash_lengths(std::string_view pattern) {
  std::vector<float> lengths;
  std::size_t index = 0;
  while (index < pattern.size()) {
    if (is_space(pattern[index]) || pattern[index] == ',') {
      ++index;
      continue;
    }
    std::size_t end = index;
    while (end < pattern.size() && !is_space(pattern[end]) && pattern[end] != ',') {
      ++end;
    }
    const char* const first = pattern.data() + index;
    const char* const last = pattern.data() + end;
    float value = 0.0f;
    const std::from_chars_result result = std::from_chars(first, last, value);
    if (result.ec == std::errc{} && result.ptr == last && std::isfinite(value)) {
      lengths.push_back(mm_to_dip(value));
    }
    index = end;
  }
  return lengths;
}

// Appends one glyph run per TextCode of `text`.
void add_text_runs(const TextObject& text, FontStore& fonts, DisplayList& list,
                   const Frame& frame) {
  const ResolvedFont font = fonts.resolve(text);
  const std::uint32_t color = text_color(text);
  // One ramp per object, however many codes it sets: every run of the object paints the same
  // gradient.
  const int gradient =
      append_paint(list, text.fill, text.boundary, static_cast<float>(text.alpha) / 255.0f,
                   frame);
  // The pen is a paint of its own: a hollow title's outline is one more ramp in the same list, and
  // its colour stands in for it when it is solid.
  const int stroke_gradient =
      text.stroke_on
          ? append_paint(list, text.stroke, text.boundary,
                         static_cast<float>(text.alpha) / 255.0f, frame)
          : -1;
  const std::uint32_t stroke_color =
      text.stroke_on
          ? paint_word(text.stroke, text.alpha)
          : 0xFF000000u;

  Matrix ctm;  // identity unless the object carries one
  if (text.ctm) {
    ctm = *text.ctm;
  }
  // The uniform scale the run's own millimetre space is drawn at -- its own CTM's, times whatever
  // the container it sits in applies -- is what the em size and every DeltaX advance follow.
  const float scale = ctm_scale(ctm) * ctm_scale(frame);
  const float size_dip = mm_to_dip(text.size_mm * scale);

  // `ReadDirection` (表 47): 90 and 270 run the characters down and up the page, one a row;
  // 180 walks the pen leftwards. `CharDirection` then turns each character on its row.
  const int read_direction = text.read_direction;
  const bool vertical = read_direction == 90 || read_direction == 270;
  // A row of a 270 column sits above the one before it, so its step is upwards.
  const float row_step = read_direction == 270 ? -size_dip : size_dip;
  const int turn = text.char_direction;

  const TextShared shared{
      text,
      frame,
      font,
      color,
      gradient,
      stroke_gradient,
      stroke_color,
      ctm,
      scale,
      size_dip,
      row_step,
      vertical,
      turn,
      read_direction,
  };

  // Each code answers to the `CGTransform` entries the schema groups before it, whose positions
  // count from that code's own first character (表 48).
  int code_index = 0;
  for (const TextCode& code : text.codes) {
    paint_code(code, shared, code_index, list);
    ++code_index;
  }
}

}  // namespace ofd
