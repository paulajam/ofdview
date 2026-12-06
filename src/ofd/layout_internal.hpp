#pragma once

// The state one page's layout pass carries, and the painters that read it. Every object a page
// draws needs the same two stores -- each embedded font resolved once per package entry and each
// image file read once per page -- and the same display list to append to. Held on one object,
// an object painter can move into a file of its own and still reach them; layout.hpp describes
// what the pass as a whole reads and produces. The helpers both layout files call -- the frame
// arithmetic and the paint word an object fills or strokes with -- are here for the same reason:
// one spelling of each, whichever file reaches for it.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/content.hpp"
#include "ofd/display_list.hpp"
#include "ofd/layout.hpp"

namespace ofd {

// Where a container's own space sits on the page, in millimetres: page = linear . p + translation.
// A page's content is drawn in the page's own space, so the frame starts as the identity; a
// composite hands its children the frame its own Boundary and CTM make, and a nested composite
// composes again -- three nested turns of 120 degrees come back to the identity, which is exactly
// what a sample checks.
using Frame = Matrix;

inline float transform_x(const Matrix& m, float x, float y) { return m.a * x + m.c * y + m.e; }

inline float transform_y(const Matrix& m, float x, float y) { return m.b * x + m.d * y + m.f; }

// The uniform scale a CTM applies to text: the square root of its determinant, which
// halves for a 0.5 scale and stays 1 for a rotation. A degenerate matrix scales the run
// to nothing, which is what such a matrix means.
inline float ctm_scale(const Matrix& m) { return std::sqrt(std::abs(m.a * m.d - m.b * m.c)); }

// `outer` applied to what `inner` produces, both in millimetres.
inline Frame compose(const Frame& outer, const Frame& inner) {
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
inline Frame object_frame(const BBox& boundary, const std::optional<Matrix>& ctm) {
  Frame frame = ctm.value_or(Matrix{});
  frame.e += boundary.x;
  frame.f += boundary.y;
  return frame;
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

// How deep composites may nest. A composite holds objects, and a hostile document could nest them
// without bound; 32 is far past any real group, where one composite holding another is already
// unusual.
inline constexpr int kMaxCompositeDepth = 32;

// What a ContentObject holds, read off the variant: its clips, its Boundary, its CTM and
// whether the Boundary is stated at all. A composite answers them like any other graphic unit
// -- 表 34 gives every unit those three attributes -- so a painter that brackets an object
// with its clips and its box does not have to switch on the type first.
const std::vector<ClipArea>& object_clips(const ContentObject& object);
const BBox& object_boundary(const ContentObject& object);
std::optional<Matrix> object_ctm(const ContentObject& object);
bool object_has_boundary(const ContentObject& object);

// A unit's `Alpha` attribute (表 34) multiplied into a paint's own opacity, in BGRA: what a path
// fills or strokes with, what an image's opacity reads, and what a text object's outline is
// coloured with.
std::uint32_t paint_word(const Paint& paint, int alpha);
// The same `Alpha` as the 0..1 opacity an item carries.
float object_opacity(int alpha);

// One `DashPattern` string as dash and gap lengths in DIP: a text object's outline is dashed with
// the same pen a path is, so both read it here.
std::vector<float> dash_lengths(std::string_view pattern);

// The region a Boundary clips to, as segments in DIP: a rectangle in the container's own space,
// placed on the page by `frame`; the identity is what a page block's box asks for.
ClipItem clip_item(const BBox& box, const Frame& frame = Frame{});

// The ramp one paint carries, appended to the list as a GradientItem; -1 when the paint is only a
// colour.
int append_paint(DisplayList& list, const Paint& paint, const BBox& boundary, float alpha,
                 const Frame& frame);

// Appends one glyph run per TextCode of `text`. It takes the list it writes to because a clip
// area's text is laid out into a list of its own, so its glyph outlines never reach the page's.
void add_text_runs(const TextObject& text, FontStore& fonts, DisplayList& list, const Frame& frame);

// One page's layout pass. What every object on the page shares -- the fonts resolved so far, the
// images collected so far, the display list being written -- it keeps on itself, so that object
// painters are methods that read that state instead of parameters every call has to carry.
class PagePainter {
 public:
  PagePainter(const LayoutInput& in, DisplayList& list);
  // Paints every layer of one slot. `slot` unset paints all layers in document order:
  // what a template page's own content asks for.
  void paint_layers(const PageContent& content, std::optional<PaintOrder> slot);

 private:
  void paint_object(const ContentObject& object, const Frame& frame, int depth);
  void paint_text(const TextObject& text, const Frame& frame);
  void paint_path(const PathObject& path, const Frame& frame);
  void paint_image(const ImageObject& image, const Frame& frame);

  std::optional<ClipItem> clip_area_item(const ClipArea& area, const Frame& frame);

  FontStore fonts_;
  ImageStore images_;
  DisplayList& list_;
  const LayoutInput& in_;
};

}  // namespace ofd
