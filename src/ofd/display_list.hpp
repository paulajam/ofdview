#pragma once

// The display list: one laid-out page in DIPs, in paint order, and nothing else. No
// millimetre, no Direct2D and no Windows type appears here, so the layout pass can be
// tested on its own and the renderer has a fixed, platform-independent input.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace ofd {

// One path segment, already in DIP. MoveTo and LineTo use x[0], x[1]; CubicTo uses two
// control points and the end point (x[0..5]); Close uses none.
struct PathSeg {
  enum class Kind { MoveTo, LineTo, CubicTo, Close };
  Kind kind{Kind::MoveTo};
  float x[6]{};
};

// One text run: a single OFD TextCode, the characters it draws and where they start.
// The renderer maps `utf8` to glyphs with whatever font it can find for `font_family`.
struct GlyphRunItem {
  // The font request. `embedded_font` indexes DisplayList::embedded_fonts and is -1
  // when the run has no embedded file to load. OFD's Font entry says nothing about
  // weight or slant, so `bold` and `italic` stay false.
  std::string font_family;
  bool bold{false};
  bool italic{false};
  int embedded_font{-1};
  float size_dip{0};

  std::string utf8;
  // One advance per UTF-8 character -- never per byte. 0 means "let the font measure
  // this character", and an empty list means that for every character.
  std::vector<float> advances_dip;

  // Baseline origin of the first character, in page DIP.
  float origin_x{0};
  float origin_y{0};

  // 0xAARRGGBB, with the text object's Alpha already multiplied in.
  std::uint32_t color_bgra{0xFF000000};

  // The accumulated CTM the run is drawn under (a b c d e f), identity when nothing
  // transforms the text. The object's translation and scale are already folded into
  // origin_x/origin_y and size_dip, so only rotation and skew are left to reach the
  // renderer through this matrix.
  float transform[6]{1, 0, 0, 1, 0, 0};
};

// One path, filled and/or stroked. `fill` and `stroke` are 0xAARRGGBB and unset when the
// object paints nothing with them; `dash` holds dash and gap lengths in DIP and is empty
// for a solid stroke.
struct PathItem {
  std::vector<PathSeg> segs;
  bool even_odd{false};
  std::optional<std::uint32_t> fill;
  std::optional<std::uint32_t> stroke;
  float stroke_width_dip{0};
  std::vector<float> dash;
  bool round_join{false};
  bool round_cap{false};
};

// One image placed on the page: `image_index` indexes DisplayList::images, `dest_*` is
// the destination rectangle in page DIP.
struct ImageItem {
  int image_index{-1};
  float dest_x{0};
  float dest_y{0};
  float dest_w{0};
  float dest_h{0};
};

// Pushes a clip region bounded by `segs`; the matching ClipPopItem, after the items it
// clips, pops it. The two always come in pairs.
struct ClipItem {
  std::vector<PathSeg> segs;
  bool even_odd{false};
};

struct ClipPopItem {};

// One image the renderer has to decode, named by the OFD MultiMedia resource the page
// references; ImageItem::image_index indexes these.
struct ImageRequest {
  std::string resource_id;
};

// One embedded font file the renderer can register, indexed by
// GlyphRunItem::embedded_font. `family_name` is the name to register it under.
struct EmbeddedFont {
  std::string family_name;
  std::vector<std::byte> bytes;
};

// One page ready to draw: the page box and the items in paint order.
struct DisplayList {
  float width_dip{0};
  float height_dip{0};

  std::vector<std::variant<GlyphRunItem, PathItem, ImageItem, ClipItem, ClipPopItem>> items;

  std::vector<ImageRequest> images;
  std::vector<EmbeddedFont> embedded_fonts;

  // Text that fell back to a system font even though the document asked for an embedded
  // one, plus text whose font resource could not be resolved at all. 0 means every font
  // the page asked for was found.
  int degraded_font_count{0};
};

}  // namespace ofd
