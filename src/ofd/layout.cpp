#include "ofd/layout.hpp"
#include "ofd/layout_internal.hpp"

#include <optional>
#include <string>
#include <utility>

#include "ofd/content.hpp"
#include "ofd/display_list.hpp"
#include "ofd/resources.hpp"
#include "ofd/types.hpp"
#include "ofd/units.hpp"

namespace ofd {

PagePainter::PagePainter(const LayoutInput& in, DisplayList& list)
    : fonts_(in, list), images_(in, list), list_(list), in_(in) {}

// A clip area's text is laid out into a list of its own -- see clip_area_item -- so the glyph
// runs are still built by a function that takes the list it appends to; painting the page's
// text is that function writing to this painter's store and list.
void PagePainter::paint_text(const TextObject& text, const Frame& frame) {
  add_text_runs(text, fonts_, list_, frame);
}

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

  PagePainter painter(in, list);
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
      painter.paint_layers(*template_content, std::nullopt);
    }
    painter.paint_layers(content, slot);
  }
  return list;
}

}  // namespace ofd
