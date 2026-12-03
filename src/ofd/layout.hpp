#pragma once

// The layout pass: page content in millimetres plus the resource tables become the
// platform-independent display list in DIPs that a renderer draws.
//
// Text is laid out here: each OFD TextCode becomes one glyph run at its transformed
// origin, with its font resolved and its embedded file loaded into the display list.
// Path, image and clip layout (path data, destination rectangles, clip regions) belongs
// to the geometry pass that extends this one.
//
// Matrices: only object CTMs exist in the model. An OFD 1.x PageBlock carries a Boundary
// (the clip, modelled as Layer::clip) and a Layer carries no transform at all, so a
// text object's own CTM is the only matrix composed here. DisplayList items therefore
// carry no accumulated matrix: GlyphRunItem::transform is reserved for the residual
// linear part of that one object CTM -- the rotation and skew that origin_x/origin_y and
// size_dip cannot express once they hold the translation and scale.

#include <cstddef>
#include <functional>
#include <string_view>
#include <vector>

#include "ofd/content.hpp"
#include "ofd/display_list.hpp"
#include "ofd/resources.hpp"
#include "ofd/types.hpp"

namespace ofd {

// Everything layout_page() reads. `content` is the page's parsed Content.xml; `page` is
// the size Document.xml declares, used only when the content carries no usable
// PhysicalBox. A null `content` lays out an empty page, and a null `page` costs only that
// fallback. `res` resolves Font references and may be null when the document declares no
// resources. `fetch_entry` reads one package entry by name -- normally
// Package::read_entry -- to load each embedded font the text references.
struct LayoutInput {
  const PageContent* content{nullptr};
  const PageInfo* page{nullptr};
  const ResourceSet* res{nullptr};
  std::function<std::vector<std::byte>(std::string_view)> fetch_entry;
};

// Lays out one page. Never throws: an unresolvable font resource, an embedded font file
// the package does not ship, and an exception of any kind from `fetch_entry` all degrade
// the affected text to a system font and are counted in DisplayList::degraded_font_count.
DisplayList layout_page(const LayoutInput& in);

}  // namespace ofd
