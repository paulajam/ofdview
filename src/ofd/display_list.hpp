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

  // The residual linear part of the object's CTM (a b c d e f): the identity when the CTM
  // only translates and scales, because origin_x/origin_y and size_dip already carry
  // both. A rotation or a shear is left here for the renderer to apply about the run
  // origin, so the run turns with the page instead of standing upright.
  float transform[6]{1, 0, 0, 1, 0, 0};
};

// One path, filled and/or stroked. `fill` and `stroke` are 0xAARRGGBB and unset when the
// object paints nothing with them; `dash` holds dash and gap lengths in DIP and is empty
// for a solid stroke.
//
// Unlike a text run, whose origin and size already carry the object's CTM, a path's
// points stay in the object's own space: `segs` are converted to DIP but not transformed,
// and the renderer applies `transform` -- that same CTM, with its translation converted to
// DIP -- to the points, the stroke width and the dash lengths alike, so the whole path
// scales and turns with the page.
struct PathItem {
  std::vector<PathSeg> segs;
  bool even_odd{false};
  std::optional<std::uint32_t> fill;
  std::optional<std::uint32_t> stroke;
  float stroke_width_dip{0};
  std::vector<float> dash;
  bool round_join{false};
  bool round_cap{false};
  float transform[6]{1, 0, 0, 1, 0, 0};
};

// One image placed on the page: `image_index` indexes DisplayList::images and `dest_*` is
// the destination rectangle in page DIP. That rectangle is the object's Boundary as
// written, converted to DIP and *not* folded through the CTM; `transform` is the CTM,
// with its translation converted to DIP, and the renderer applies it to the destination
// rectangle (and to the decoded image) -- so a rotated, skewed or mirrored image is drawn
// turned, instead of being stretched into the box that contains its turned corners.
struct ImageItem {
  int image_index{-1};
  float dest_x{0};
  float dest_y{0};
  float dest_w{0};
  float dest_h{0};
  float transform[6]{1, 0, 0, 1, 0, 0};
};

// Pushes a clip region bounded by `segs`; the matching ClipPopItem, after the items it
// clips, pops it. The two always come in pairs.
struct ClipItem {
  std::vector<PathSeg> segs;
  bool even_odd{false};
};

struct ClipPopItem {};

// One image the renderer has to decode, named by the OFD MultiMedia resource the page
// references; ImageItem::image_index indexes these. `bytes` is the encoded file (PNG,
// JPEG, ...) as the layout pass read it out of the package, so the renderer never touches
// the archive or the disk; it is empty when the document names no resource the tables
// know, or one the package does not ship, and the image is then simply not painted.
struct ImageRequest {
  std::string resource_id;
  std::vector<std::byte> bytes;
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
