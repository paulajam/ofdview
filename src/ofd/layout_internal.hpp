#pragma once

// The state one page's layout pass carries, and the painters that read it. Every object a page
// draws needs the same two stores -- each embedded font resolved once per package entry and each
// image file read once per page -- and the same display list to append to. Held on one object,
// an object painter can move into a file of its own and still reach them; layout.hpp describes
// what the pass as a whole reads and produces.

#include <cstddef>
#include <map>
#include <optional>
#include <string>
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

// What a ContentObject holds, read off the variant: its clips, its Boundary, its CTM and
// whether the Boundary is stated at all. A composite answers them like any other graphic unit
// -- 表 34 gives every unit those three attributes -- so a painter that brackets an object
// with its clips and its box does not have to switch on the type first.
const std::vector<ClipArea>& object_clips(const ContentObject& object);
const BBox& object_boundary(const ContentObject& object);
std::optional<Matrix> object_ctm(const ContentObject& object);
bool object_has_boundary(const ContentObject& object);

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
