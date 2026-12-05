#include "ofd/layout.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "ofd/color.hpp"
#include "ofd/content.hpp"
#include "ofd/display_list.hpp"
#include "ofd/path_data.hpp"
#include "ofd/resources.hpp"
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

float transform_x(const Matrix& m, float x, float y) { return m.a * x + m.c * y + m.e; }

float transform_y(const Matrix& m, float x, float y) { return m.b * x + m.d * y + m.f; }

// The uniform scale a CTM applies to text: the square root of its determinant, which
// halves for a 0.5 scale and stays 1 for a rotation. A degenerate matrix scales the run
// to nothing, which is what such a matrix means.
float ctm_scale(const Matrix& m) { return std::sqrt(std::abs(m.a * m.d - m.b * m.c)); }

// The object's CTM as the renderer applies it to geometry that is already in DIP: the
// linear part is unchanged, because the uniform millimetre-to-DIP scale cancels out of it,
// and the translation is converted like every other coordinate. Identity when the object
// carries no CTM.
void write_transform(const std::optional<Matrix>& ctm, float out[6]) {
  const Matrix m = ctm.value_or(Matrix{});
  out[0] = m.a;
  out[1] = m.b;
  out[2] = m.c;
  out[3] = m.d;
  out[4] = mm_to_dip(m.e);
  out[5] = mm_to_dip(m.f);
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

// How deep composites may nest. A composite holds objects, and a hostile document could nest them
// without bound; 32 is far past any real group, where one composite holding another is already
// unusual.
constexpr int kMaxCompositeDepth = 32;

// Where a container's own space sits on the page, in millimetres: page = linear . p + translation.
// A page's content is drawn in the page's own space, so the frame starts as the identity; a
// composite hands its children the frame its own Boundary and CTM make, and a nested composite
// composes again -- three nested turns of 120 degrees come back to the identity, which is exactly
// what a sample checks.
using Frame = Matrix;

// `outer` applied to what `inner` produces, both in millimetres.
Frame compose(const Frame& outer, const Frame& inner) {
  Frame out;
  out.a = outer.a * inner.a + outer.c * inner.b;
  out.b = outer.b * inner.a + outer.d * inner.b;
  out.c = outer.a * inner.c + outer.c * inner.d;
  out.d = outer.b * inner.c + outer.d * inner.d;
  out.e = outer.a * inner.e + outer.c * inner.f + outer.e;
  out.f = outer.b * inner.e + outer.d * inner.f + outer.f;
  return out;
}

// One object's own placement in its container: page = Boundary origin + CTM(local), which is the
// composition a path, a text code and a picture all use.
Frame object_frame(const BBox& boundary, const std::optional<Matrix>& ctm) {
  Frame frame = ctm.value_or(Matrix{});
  frame.e += boundary.x;
  frame.f += boundary.y;
  return frame;
}

// The object's colour with OFD's 0-255 Alpha attribute multiplied into the colour's own
// opacity; to_bgra() clamps the product once it is known.
std::uint32_t text_color(const TextObject& text) {
  Color color = text.fill.color;
  color.alpha *= static_cast<float>(text.alpha) / 255.0f;
  return to_bgra(color);
}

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

// One paint as the display list stores it: a solid colour, plus the index of the ramp it also
// carries in DisplayList::gradients (-1 when it is only the colour). The gradient's geometry
// is the object's own frame -- page millimetres from the object's Boundary origin -- so the
// Boundary is added and the CTM is not: a document writes a ramp that sweeps across the page,
// and every object painted with it takes its own slice of that one ramp.
//
// `alpha` is the object's own 0..1 `Alpha`, multiplied into the colour and into every stop of
// the ramp: a foreground watermark is the same paint, laid down this transparent.
int append_paint(DisplayList& list, const Paint& paint, const BBox& boundary, float alpha,
                 const Frame& frame) {
  if (!paint.gradient) {
    return -1;
  }
  const Gradient& source = *paint.gradient;
  GradientItem item;
  item.kind = source.kind == Gradient::Kind::Radial ? GradientItem::Kind::Radial
                                                   : GradientItem::Kind::Axial;
  // The ramp is written in the object's own millimetres, so the container's frame places it: a
  // composite that turns its children turns their ramps with them, and a scaled frame scales the
  // radii the same way it scales the picture.
  item.x0 = mm_to_dip(transform_x(frame, boundary.x + source.start_x, boundary.y + source.start_y));
  item.y0 = mm_to_dip(transform_y(frame, boundary.x + source.start_x, boundary.y + source.start_y));
  item.x1 = mm_to_dip(transform_x(frame, boundary.x + source.end_x, boundary.y + source.end_y));
  item.y1 = mm_to_dip(transform_y(frame, boundary.x + source.end_x, boundary.y + source.end_y));
  const float radius_scale = ctm_scale(frame);
  item.r0 = mm_to_dip(source.start_radius * radius_scale);
  item.r1 = mm_to_dip(source.end_radius * radius_scale);
  item.extend = source.extend;
  for (const GradientStop& stop : source.stops) {
    Color color = stop.color;
    color.alpha *= alpha;
    item.stops.push_back(GradientStopItem{stop.position, to_bgra(color)});
  }
  // Both rasterisers want the stops in order, and neither takes the same position twice: the
  // last stop written at a position wins, which keeps the reading a document's own order gives.
  std::stable_sort(item.stops.begin(), item.stops.end(),
                   [](const GradientStopItem& a, const GradientStopItem& b) {
                     return a.position < b.position;
                   });
  std::vector<GradientStopItem> collapsed;
  for (const GradientStopItem& stop : item.stops) {
    if (!collapsed.empty() && collapsed.back().position == stop.position) {
      collapsed.back() = stop;
      continue;
    }
    collapsed.push_back(stop);
  }
  item.stops = std::move(collapsed);
  list.gradients.push_back(std::move(item));
  return static_cast<int>(list.gradients.size()) - 1;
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

// What a text object's Font reference resolved to: the family the renderer may find
// system-wide, and the index of the loaded embedded file (-1 when there is none).
struct ResolvedFont {
  std::string family;
  int embedded_font{-1};
  // 表 44's shape hints, which a system stand-in for a missing family is matched against.
  bool serif{false};
  bool fixed_width{false};
  // The face the resource names is itself bold or slanted: `Bold`/`Italic` on CT_Font.
  bool bold{false};
  bool italic{false};
};

// Resolves the fonts one page's text objects reference. Each embedded file is read once
// per package entry however many objects ask for it, and a failed read is remembered so
// the archive is not reopened for every run that shares it.
class FontStore {
 public:
  FontStore(const LayoutInput& in, DisplayList& list) : in_(in), list_(list) {}

  ResolvedFont resolve(const TextObject& text) {
    ResolvedFont resolved;
    const FontRes* font = in_.res == nullptr ? nullptr : in_.res->font(text.font_id);
    if (font == nullptr) {
      ++list_.degraded_font_count;
      return resolved;
    }
    // A family name is what a system font is chosen by; FontName is the full name of the
    // face and only stands in when the document leaves FamilyName out.
    resolved.family = font->family_name.empty() ? font->font_name : font->family_name;
    resolved.bold = font->bold;
    resolved.italic = font->italic;
    resolved.serif = font->serif;
    resolved.fixed_width = font->fixed_width;
    if (font->base_loc.empty()) {
      return resolved;
    }
    resolved.embedded_font = embedded_index(font->base_loc, resolved.family);
    if (resolved.embedded_font < 0) {
      ++list_.degraded_font_count;
    }
    return resolved;
  }

 private:
  // Index of `entry`'s file in DisplayList::embedded_fonts, or -1 when it cannot be read.
  int embedded_index(const std::string& entry, const std::string& family) {
    const auto cached = embedded_by_entry_.find(entry);
    if (cached != embedded_by_entry_.end()) {
      return cached->second;
    }
    int index = -1;
    if (in_.fetch_entry) {
      std::vector<std::byte> bytes;
      try {
        bytes = in_.fetch_entry(entry);
      } catch (...) {
        // A font the package names but does not ship is a degraded page, not a failed
        // one: the run falls back to the system font of the same family. Everything is
        // caught, not just std::exception, so layout_page() can promise never to throw.
      }
      if (!bytes.empty()) {
        index = static_cast<int>(list_.embedded_fonts.size());
        list_.embedded_fonts.push_back(EmbeddedFont{family, std::move(bytes)});
      }
    }
    embedded_by_entry_.emplace(entry, index);
    return index;
  }

  const LayoutInput& in_;
  DisplayList& list_;
  std::map<std::string, int> embedded_by_entry_;
};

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

// One `DashPattern` string as dash and gap lengths in DIP; declared here because the text run reads
// the same pen a path does and this is where that pen's dashes are turned into the display list's.
std::vector<float> dash_lengths(std::string_view pattern);

// Appends one glyph run per TextCode of `text`.
void add_text(const TextObject& text, FontStore& fonts, DisplayList& list, const Frame& frame) {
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

  // Each code answers to the `CGTransform` entries the schema groups before it, whose positions
  // count from that code's own first character (表 48).
  int code_index = 0;
  for (const TextCode& code : text.codes) {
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
    ++code_index;
  }
}

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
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

// One path: its segments parsed from the OFD `Data` string and converted to DIP, its paint
// and stroke parameters, and the object CTM for the renderer to apply on top. A path whose
// data yields no segment draws nothing and adds no item.
void add_path(const PathObject& path, DisplayList& list, const Frame& frame) {
  std::vector<PathSeg> segs = parse_path_data(path.data);
  if (segs.empty()) {
    return;
  }
  for (PathSeg& seg : segs) {
    // The path's points stay in the object's own space and are converted to DIP only; the
    // Boundary and the CTM travel in the item's transform, which maps them onto the page.
    const int coordinates =
        seg.kind == PathSeg::Kind::Close ? 0 : (seg.kind == PathSeg::Kind::CubicTo ? 6 : 2);
    for (int index = 0; index < coordinates; ++index) {
      seg.x[index] = mm_to_dip(seg.x[index]);
    }
  }

  PathItem item;
  item.segs = std::move(segs);
  // `Alpha` on the unit multiplies both the colour and the ramp, which is what makes a
  // translucent watermark path translucent instead of opaque black.
  const float alpha = object_opacity(path.alpha);
  if (path.fill) {
    item.fill = paint_word(*path.fill, path.alpha);
    item.fill_gradient = append_paint(list, *path.fill, path.boundary, alpha, frame);
  }
  if (path.stroke) {
    item.stroke = paint_word(*path.stroke, path.alpha);
    item.stroke_gradient = append_paint(list, *path.stroke, path.boundary, alpha, frame);
  }
  item.even_odd = path.even_odd;
  item.stroke_width_dip = mm_to_dip(path.line_width_mm);
  item.dash = dash_lengths(path.dash_pattern);
  item.dash_offset_dip = mm_to_dip(path.dash_offset_mm);
  item.cap = path.cap;
  item.join = path.join;
  item.miter_limit = path.miter_limit;
  // page = container frame o (Boundary + CTM(local)), the same composition a text code uses: the
  // CTM's linear part rotates or scales the points, the Boundary origin is added after it, and the
  // frame of whatever holds the object places the result -- the identity at the top of a page.
  const Frame page = compose(frame, object_frame(path.boundary, path.ctm));
  item.transform[0] = page.a;
  item.transform[1] = page.b;
  item.transform[2] = page.c;
  item.transform[3] = page.d;
  item.transform[4] = mm_to_dip(page.e);
  item.transform[5] = mm_to_dip(page.f);
  list.items.push_back(std::move(item));
}

// One ImageRequest per distinct MultiMedia resource: several ImageObjects may place the
// same image, and the renderer should decode it once. Each request carries the file itself,
// read here so that painting a page never reopens the package.
class ImageStore {
 public:
  ImageStore(const LayoutInput& in, DisplayList& list) : in_(in), list_(list) {}

  int index_for(const std::string& resource_id) {
    const auto cached = index_by_id_.find(resource_id);
    if (cached != index_by_id_.end()) {
      return cached->second;
    }
    const int index = static_cast<int>(list_.images.size());
    ImageRequest request;
    request.resource_id = resource_id;
    request.bytes = read_resource(resource_id);
    list_.images.push_back(std::move(request));
    index_by_id_.emplace(resource_id, index);
    return index;
  }

 private:
  // The encoded bytes of `resource_id`'s file, or empty when the tables do not hold the
  // resource, when the package does not ship the entry, or when reading it fails. Nothing
  // here may throw: a page whose image is missing still lays out, and the renderer leaves
  // that one picture out.
  std::vector<std::byte> read_resource(const std::string& resource_id) {
    const MultimediaRes* const media =
        in_.res == nullptr ? nullptr : in_.res->multimedia(resource_id);
    if (media == nullptr || media->media_file.empty() || !in_.fetch_entry) {
      return {};
    }
    try {
      return in_.fetch_entry(media->media_file);
    } catch (...) {
      // Everything is caught, not just std::exception, so layout_page() can promise never
      // to throw.
      return {};
    }
  }

  const LayoutInput& in_;
  DisplayList& list_;
  std::map<std::string, int> index_by_id_;
};

// One image in its destination rectangle. An OFD image is drawn into the unit square and
// transformed by the object CTM; the Boundary then places it on the page. So a CTM with a
// scale draws that much of the page -- a 20x CTM is a 20 mm picture, and that is how the
// e-invoice's 20 mm QR code is written: the scale *is* the size, and the Boundary agrees with
// it.
//
// A CTM that changes no area is not that. It cannot be the size, because there is nothing to
// size with, so it is a turn of the object's own box -- how a sample writes a mirrored or
// rotated picture into a box it has already sized: `-1 0 0 1 58 0` over a 58 mm wide Boundary
// mirrors the box, translation and all. Reading such a one as the size of the unit square
// leaves a 1 mm speck in the corner, which is what the two documents disagree about: files
// written by generators write the size, files written to test a reader write the turn.
//
// An image object with no ResourceID names nothing the renderer could decode, so it adds
// neither an item nor a request.
void add_image(const ImageObject& image, ImageStore& images, DisplayList& list,
               const Frame& frame) {
  if (image.resource_id.empty()) {
    return;
  }
  ImageItem item;
  item.image_index = images.index_for(image.resource_id);
  // A mask is a picture file too: the same store reads it, and the renderer cuts the picture
  // with it after decoding both.
  if (!image.mask_id.empty()) {
    item.mask_index = images.index_for(image.mask_id);
  }
  item.opacity = object_opacity(image.alpha);
  Matrix ctm;
  if (image.ctm) {
    ctm = *image.ctm;
  }
  // The linear part's determinant is the area it multiplies: one means the image's own box is
  // what is being turned, anything else means the CTM is the picture's size.
  const float area = ctm.a * ctm.d - ctm.b * ctm.c;
  const bool turns_the_box = std::fabs(std::fabs(area) - 1.0f) <= 1e-4f;
  // What the picture is drawn into, in its own space: its box, or the unit square the CTM
  // scales. Either way the matrix then places it on the page, the Boundary's origin added to the
  // CTM's own translation -- one composition for both readings, so a turn of the box is drawn by
  // the same code that sizes a picture.
  item.dest_w = mm_to_dip(turns_the_box ? image.boundary.w : 1.0f);
  item.dest_h = mm_to_dip(turns_the_box ? image.boundary.h : 1.0f);
  const Frame page = compose(frame, object_frame(image.boundary, image.ctm));
  item.transform[0] = page.a;
  item.transform[1] = page.b;
  item.transform[2] = page.c;
  item.transform[3] = page.d;
  item.transform[4] = mm_to_dip(page.e);
  item.transform[5] = mm_to_dip(page.f);
  list.items.push_back(item);
}

// The region a Boundary clips to, as segments in DIP: a rectangle in the container's own space, put
// on the page by `frame`. Inside a composite that turns its children the rectangle turns with
// them, which is why it is built as four corners rather than as two ranges. A page block's box is
// written in the page's own space, so the default frame -- the identity -- is what it asks for.
ClipItem clip_item(const BBox& box, const Frame& frame = Frame{}) {
  // The boundary is not normalised by content.cpp, so an inverted rectangle (negative width or
  // height) is folded the right way round here -- as the image placement does -- instead of
  // clipping everything away.
  const float left = std::min(box.x, box.x + box.w);
  const float top = std::min(box.y, box.y + box.h);
  const float right = std::max(box.x, box.x + box.w);
  const float bottom = std::max(box.y, box.y + box.h);
  ClipItem clip;
  const float corners[4][2] = {{left, top}, {right, top}, {right, bottom}, {left, bottom}};
  for (int index = 0; index < 4; ++index) {
    const float x = transform_x(frame, corners[index][0], corners[index][1]);
    const float y = transform_y(frame, corners[index][0], corners[index][1]);
    clip.segs.push_back(PathSeg{index == 0 ? PathSeg::Kind::MoveTo : PathSeg::Kind::LineTo,
                                {mm_to_dip(x), mm_to_dip(y)}});
  }
  clip.segs.push_back(PathSeg{PathSeg::Kind::Close, {}});
  return clip;
}


// The clip one `ofd:Clip` region describes, in page DIP. 8.4 makes the region the union of its
// areas, so every path becomes one more contour of a single geometry and every text area one more
// run of glyph outlines; wrapping each area in a clip of its own would intersect them instead.
std::optional<ClipItem> clip_area_item(const ClipArea& area, const Frame& frame, FontStore& fonts) {
  ClipItem clip;
  bool all_even_odd = true;
  for (const ClipArea::Area& path : area.paths) {
    std::vector<PathSeg> segs = parse_path_data(path.data);
    if (segs.empty()) {
      continue;
    }
    // The path is drawn where its own numbers put it: a clip is authored inside the object it cuts,
    // in the area's own millimetres, and its Boundary is the extent those numbers describe -- not a
    // box to stretch them into. Scaling the geometry into the Boundary turned a 43 mm ellipse
    // written across an 80 mm area into the whole area, which is what a clipped picture looked like
    // next to a reader that draws it as written.
    const Matrix area_ctm = path.area_ctm.value_or(Matrix{});
    all_even_odd = all_even_odd && path.even_odd;
    for (PathSeg seg : segs) {
      // Close carries no coordinates; the other segments carry one point or, for a cubic, its two
      // control points and its end point.
      const std::size_t values = seg.kind == PathSeg::Kind::CubicTo  ? std::size_t{6}
                                 : seg.kind == PathSeg::Kind::Close ? std::size_t{0}
                                                                    : std::size_t{2};
      for (std::size_t index = 0; index + 1 < values; index += 2) {
        const float placed_x = transform_x(area_ctm, seg.x[index], seg.x[index + 1]);
        const float placed_y = transform_y(area_ctm, seg.x[index], seg.x[index + 1]);
        // The area's coordinates are in the space the object's own numbers are written in, which is
        // what `frame` carries from there to the page: the object's Boundary origin and CTM, and the
        // frame of whatever container holds it. A turned group turns its clip with it.
        seg.x[index] = mm_to_dip(transform_x(frame, placed_x, placed_y));
        seg.x[index + 1] = mm_to_dip(transform_y(frame, placed_x, placed_y));
      }
      clip.segs.push_back(seg);
    }
  }
  // A text area is a text object whose glyph outlines are the region: it is laid out exactly as the
  // painted text is, so the outline cuts where the letters are.
  for (const ClipText& text : area.texts) {
    TextObject object;
    object.font_id = text.font_id;
    object.boundary = text.boundary;
    object.has_boundary = text.has_boundary;
    object.size_mm = text.size_mm;
    object.weight = text.weight;
    object.italic = text.italic;
    object.hscale = text.hscale;
    object.read_direction = text.read_direction;
    object.char_direction = text.char_direction;
    object.ctm = text.ctm;
    object.codes = text.codes;
    object.glyph_maps = text.glyph_maps;
    DisplayList runs;
    add_text(object, fonts, runs, frame);
    for (auto& item : runs.items) {
      if (auto* run = std::get_if<GlyphRunItem>(&item)) {
        clip.texts.push_back(std::move(*run));
      }
    }
  }
  if (clip.segs.empty() && clip.texts.empty()) {
    return std::nullopt;
  }
  // The areas of one clip are unioned, and a union of overlapping contours is what a winding rule
  // fills; even-odd would punch the overlap out. It is kept for the single area that asks for it,
  // which is the shape a document writes for a ring.
  clip.even_odd = all_even_odd && clip.texts.empty() && clip.segs.size() > 0;
  return clip;
}

// Appends one layer's items in paint order, bracketing a clipped layer with its clip pair.
// `slot` selects the layers of one `Type`; no slot paints every layer in document order, which
// is what a template page's own content asks for (its layers keep their internal order).
// One object's clips and its own box, whichever kind it is -- a composite included, since a group is
// a graphic unit like any other and 表 34 gives it the same three attributes.
const std::vector<ClipArea>& object_clips(const ContentObject& object) {
  static const std::vector<ClipArea> kNone;
  if (const TextObject* text = std::get_if<TextObject>(&object)) {
    return text->clips;
  }
  if (const PathObject* path = std::get_if<PathObject>(&object)) {
    return path->clips;
  }
  if (const ImageObject* image = std::get_if<ImageObject>(&object)) {
    return image->clips;
  }
  if (const std::shared_ptr<CompositeObject>* composite =
          std::get_if<std::shared_ptr<CompositeObject>>(&object)) {
    return (*composite)->clips;
  }
  return kNone;
}

const BBox& object_boundary(const ContentObject& object) {
  static const BBox kNone;
  if (const TextObject* text = std::get_if<TextObject>(&object)) {
    return text->boundary;
  }
  if (const PathObject* path = std::get_if<PathObject>(&object)) {
    return path->boundary;
  }
  if (const ImageObject* image = std::get_if<ImageObject>(&object)) {
    return image->boundary;
  }
  if (const std::shared_ptr<CompositeObject>* composite =
          std::get_if<std::shared_ptr<CompositeObject>>(&object)) {
    return (*composite)->boundary;
  }
  return kNone;
}

std::optional<Matrix> object_ctm(const ContentObject& object) {
  if (const TextObject* text = std::get_if<TextObject>(&object)) {
    return text->ctm;
  }
  if (const PathObject* path = std::get_if<PathObject>(&object)) {
    return path->ctm;
  }
  if (const ImageObject* image = std::get_if<ImageObject>(&object)) {
    return image->ctm;
  }
  if (const std::shared_ptr<CompositeObject>* composite =
          std::get_if<std::shared_ptr<CompositeObject>>(&object)) {
    return (*composite)->ctm;
  }
  return std::nullopt;
}

bool object_has_boundary(const ContentObject& object) {
  if (const TextObject* text = std::get_if<TextObject>(&object)) {
    return text->has_boundary;
  }
  if (const PathObject* path = std::get_if<PathObject>(&object)) {
    return path->has_boundary;
  }
  if (const ImageObject* image = std::get_if<ImageObject>(&object)) {
    return image->has_boundary;
  }
  if (const std::shared_ptr<CompositeObject>* composite =
          std::get_if<std::shared_ptr<CompositeObject>>(&object)) {
    return (*composite)->has_boundary;
  }
  return false;
}

// Paints one object in the frame of the container that holds it: its own box and clips bracket it,
// and its coordinates are read in that container's space. A composite then paints its children in
// the frame its own Boundary and CTM make, which is how a group of groups composes.
void paint_object(const ContentObject& object, FontStore& fonts, ImageStore& images,
                  DisplayList& list, const Frame& frame, int depth) {
  const std::vector<ClipArea>& clips = object_clips(object);
  const BBox& boundary = object_boundary(object);
  const bool has_boundary = object_has_boundary(object);
  // A Boundary places the unit and says how large it is; it does not cut the ink off at its edge.
  // Two documents say so. A sample's four groups are one figure turned 120 degrees about its own
  // centre, and they can only coincide if the corner markers that straddle the box survive -- a
  // clip cuts a circle into a dome, and a different dome on every turn. And a stroke drawn along a
  // path's own bounding rectangle has half its width outside that rectangle by construction, which
  // is how a generator writes a pen, not a mistake to trim.
  //
  // What a box with no width or no height still means is "nowhere to show anything": a sample
  // carries such a text object as a trap for readers that place it by its TextCode alone, and the
  // reference render of that page has no ink there. The attribute is optional, and a unit the file
  // left it off draws to its own edge.
  if (has_boundary && (boundary.w <= 0.0f || boundary.h <= 0.0f)) {
    return;
  }
  // An object's own `Clips` are written in its own space, so they are placed by the same frame its
  // content is: the Boundary origin and CTM inside, the container's frame outside.
  const Frame own = compose(frame, object_frame(boundary, object_ctm(object)));
  int pushed = 0;
  for (const ClipArea& area : clips) {
    if (const std::optional<ClipItem> clip = clip_area_item(area, own, fonts)) {
      list.items.push_back(*clip);
      ++pushed;
    }
  }
  if (const TextObject* text = std::get_if<TextObject>(&object)) {
    add_text(*text, fonts, list, frame);
  } else if (const PathObject* path = std::get_if<PathObject>(&object)) {
    add_path(*path, list, frame);
  } else if (const ImageObject* image = std::get_if<ImageObject>(&object)) {
    add_image(*image, images, list, frame);
  } else if (const std::shared_ptr<CompositeObject>* composite =
                 std::get_if<std::shared_ptr<CompositeObject>>(&object)) {
    if (*composite != nullptr && depth < kMaxCompositeDepth) {
      const Frame inner =
          compose(frame, object_frame((*composite)->boundary, (*composite)->ctm));
      for (const ContentObject& child : (*composite)->objects) {
        paint_object(child, fonts, images, list, inner, depth + 1);
      }
    }
  }
  for (; pushed > 0; --pushed) {
    list.items.push_back(ClipPopItem{});
  }
}

// Appends one layer's items in paint order, bracketing a clipped layer with its clip pair.
// `slot` selects the layers of one `Type`; no slot paints every layer in document order, which
// is what a template page's own content asks for (its layers keep their internal order).
void paint_layers(const PageContent& content, std::optional<PaintOrder> slot, FontStore& fonts,
                  ImageStore& images, DisplayList& list) {
  for (const Layer& layer : content.layers) {
    if (slot && layer.order != *slot) {
      continue;
    }
    // A layer whose PageBlock carried a Boundary is bracketed by a clip pair, so a page
    // of several blocks nests them in paint order: the pop always follows the items the
    // push covers. A page block's box is written in the page's own space, so its frame is the
    // identity however deep the layers nest.
    if (layer.clip) {
      list.items.push_back(clip_item(*layer.clip));
    }
    for (const ContentObject& object : layer.objects) {
      paint_object(object, fonts, images, list, Frame{}, 0);
    }
    if (layer.clip) {
      list.items.push_back(ClipPopItem{});
    }
  }
}

}  // namespace

DisplayList layout_page(const LayoutInput& in) {
  DisplayList list;
  if (in.content == nullptr) {
    return list;
  }

  const PageContent& content = *in.content;
  // Content.xml states the page size in its own PhysicalBox; a page whose box cannot be
  // read (or reads as non-positive) falls back to the size Document.xml declares.
  const float width_mm =
      content.width_mm > 0 ? content.width_mm : (in.page == nullptr ? 0.0f : in.page->width_mm);
  const float height_mm =
      content.height_mm > 0 ? content.height_mm : (in.page == nullptr ? 0.0f : in.page->height_mm);
  list.width_dip = mm_to_dip(width_mm);
  list.height_dip = mm_to_dip(height_mm);

  FontStore fonts(in, list);
  ImageStore images(in, list);
  // GB/T 33190-2016 图16: each slot is painted bottom to top -- the template of the slot, then
  // the page's own layers of it. Background first, Foreground last, so a foreground template (a
  // stamp) or a foreground layer stays over the body however the document orders it.
  const std::pair<PaintOrder, const PageContent*> slots[] = {
      {PaintOrder::Background, in.background_template},
      {PaintOrder::Body, in.body_template},
      {PaintOrder::Foreground, in.foreground_template},
  };
  for (const auto& [slot, template_content] : slots) {
    if (template_content != nullptr) {
      paint_layers(*template_content, std::nullopt, fonts, images, list);
    }
    paint_layers(content, slot, fonts, images, list);
  }
  return list;
}

}  // namespace ofd
