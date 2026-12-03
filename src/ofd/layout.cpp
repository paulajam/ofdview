#include "ofd/layout.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/color.hpp"
#include "ofd/content.hpp"
#include "ofd/display_list.hpp"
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

// The object's colour with OFD's 0-255 Alpha attribute multiplied into the colour's own
// opacity; to_bgra() clamps the product once it is known.
std::uint32_t text_color(const TextObject& text) {
  Color color = text.fill;
  color.alpha *= static_cast<float>(text.alpha) / 255.0f;
  return to_bgra(color);
}

// Per-character advances in DIP. DeltaX may be absent altogether -- then the vector stays
// empty and the renderer measures every character -- or short, in which case the missing
// characters are padded with 0 for the same reason; a list longer than the text is cut
// to the characters it can apply to. Either way the length is the character count, never
// the byte count. DeltaX is measured in the text object's own millimetre space, so the
// same `scale` that sizes the em scales the advances; leaving it out would draw a scaled
// run at its original spacing.
std::vector<float> advances(const TextCode& code, float scale) {
  if (code.delta_x_mm.empty()) {
    return {};
  }
  std::vector<float> result(utf8_length(code.text), 0.0f);
  const std::size_t given = std::min(result.size(), code.delta_x_mm.size());
  for (std::size_t i = 0; i < given; ++i) {
    result[i] = mm_to_dip(code.delta_x_mm[i] * scale);
  }
  return result;
}

// What a text object's Font reference resolved to: the family the renderer may find
// system-wide, and the index of the loaded embedded file (-1 when there is none).
struct ResolvedFont {
  std::string family;
  int embedded_font{-1};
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

// Appends one glyph run per TextCode of `text`.
void add_text(const TextObject& text, FontStore& fonts, DisplayList& list) {
  const ResolvedFont font = fonts.resolve(text);
  const std::uint32_t color = text_color(text);

  Matrix ctm;  // identity unless the object carries one
  if (text.ctm) {
    ctm = *text.ctm;
  }
  // The CTM's uniform scale applies to the run's own millimetre space: to the em size and
  // to every DeltaX advance alike.
  const float scale = ctm_scale(ctm);
  const float size_dip = mm_to_dip(text.size_mm * scale);

  for (const TextCode& code : text.codes) {
    GlyphRunItem run;
    run.font_family = font.family;
    run.embedded_font = font.embedded_font;
    run.size_dip = size_dip;
    run.utf8 = code.text;
    run.advances_dip = advances(code, scale);
    run.origin_x = mm_to_dip(transform_x(ctm, code.x, code.y));
    run.origin_y = mm_to_dip(transform_y(ctm, code.x, code.y));
    run.color_bgra = color;
    list.items.push_back(std::move(run));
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
  for (const Layer& layer : content.layers) {
    for (const ContentObject& object : layer.objects) {
      // Text is the whole of this pass: a PathObject still needs its Data parsed into
      // segments, an ImageObject its destination rectangle, and a layer's clip a
      // ClipItem/ClipPopItem pair around the items it covers.
      const TextObject* text = std::get_if<TextObject>(&object);
      if (text != nullptr) {
        add_text(*text, fonts, list);
      }
    }
  }
  return list;
}

}  // namespace ofd
