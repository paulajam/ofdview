#pragma once

// The layout pass: page content in millimetres plus the resource tables become the
// platform-independent display list in DIPs that a renderer draws.
//
// Everything a page draws is laid out here: each OFD TextCode becomes one glyph run at its
// transformed origin with its font resolved and its embedded file loaded, each PathObject
// becomes a path item with its `Data` parsed into segments, each ImageObject a placed
// destination rectangle whose image file is read out of the package, and a layer that a
// PageBlock clips is bracketed by a ClipItem/ClipPopItem pair. Colours are packed, dash and
// stroke lengths converted, and every image resource the page references collected once
// into DisplayList::images.
//
// Matrices: only object CTMs exist in the model. An OFD 1.x PageBlock carries a Boundary
// (the clip, modelled as Layer::clip) and a Layer carries no transform at all, so a
// text object's own CTM is the only matrix composed here. A text run folds that CTM's
// translation and uniform scale into its origin and size and leaves only the residual
// rotation or shear in GlyphRunItem::transform; a path's points stay in the object's own
// space, so PathItem::transform carries the whole CTM, its translation converted to DIP.
// An object's Boundary is the translation that places it on the page: a text code's
// coordinates and a path's points are measured from it. An image is the one object whose
// Boundary can also carry its size -- when the CTM's linear part is the identity the
// picture fills the Boundary -- while a scaled CTM draws the object's unit square instead.
// See ImageItem for the pair of placements.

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
// PhysicalBox. The three template pointers are the content of the page's template pages,
// one per slot the page references (`ZOrder`), and each paints directly under the layers of
// the same slot -- GB/T 33190-2016's 图16 order: background template, background layers,
// body template, body layers, foreground template, foreground layers. The page size always
// comes from `content`. A null `content` lays out an empty page, and a null `page` costs only
// that fallback. `res` resolves Font and MultiMedia references and may be null when the
// document declares no resources. `fetch_entry` reads one package entry by name --
// Package::read_entry_cached in the control, which keeps the bytes for the next layout of the
// same page -- to load each embedded font and each image file the page references.
struct LayoutInput {
  const PageContent* content{nullptr};
  const PageContent* background_template{nullptr};
  const PageContent* body_template{nullptr};
  const PageContent* foreground_template{nullptr};
  const PageInfo* page{nullptr};
  const ResourceSet* res{nullptr};
  std::function<std::vector<std::byte>(std::string_view)> fetch_entry;
};

// Lays out one page. Never throws: an unresolvable font resource, an embedded font file
// the package does not ship, an image file it does not ship, and an exception of any kind
// from `fetch_entry` all degrade the affected item -- text falls back to a system font and
// is counted in DisplayList::degraded_font_count, an image request keeps empty bytes --
// and the rest of the page still lays out.
DisplayList layout_page(const LayoutInput& in);

}  // namespace ofd
