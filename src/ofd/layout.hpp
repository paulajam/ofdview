#pragma once

// The layout pass: page content in millimetres plus the resource tables become the
// platform-independent display list in DIPs that a renderer draws.
//
// Text is laid out here: each OFD TextCode becomes one glyph run at its transformed
// origin, with its font resolved and its embedded file loaded into the display list.
// Path, image and clip layout (path data, destination rectangles, clip regions) belongs
// to the geometry pass that extends this one.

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
// the package does not ship, and an exception from `fetch_entry` all degrade the affected
// text to a system font and are counted in DisplayList::degraded_font_count.
DisplayList layout_page(const LayoutInput& in);

}  // namespace ofd
