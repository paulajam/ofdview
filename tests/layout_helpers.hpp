#pragma once

// The two things every layout test wants from a page it laid out: the items the page drew, without
// the clip pair the page itself is bracketed by, and the corners of a clip region to compare.

#include <utility>
#include <variant>
#include <vector>

#include "ofd/display_list.hpp"

namespace test {

// `list` with the page's own clip pair taken off. A page brackets everything it draws with the clip
// over its `Area`, which is a fact about the page and not about the objects a test hands it; the
// page's own bracket has tests that call `ofd::layout_page` themselves and keep it.
inline ofd::DisplayList without_page_clip(ofd::DisplayList list) {
  if (list.items.size() >= 2 && std::holds_alternative<ofd::ClipItem>(list.items.front()) &&
      std::holds_alternative<ofd::ClipPopItem>(list.items.back())) {
    list.items.erase(list.items.begin());
    list.items.pop_back();
  }
  return list;
}

// The corners a clip's first four segments walk, as the region it cuts: (left, top), (right, top),
// (right, bottom), (left, bottom). Empty when the region is not a closed rectangle.
inline std::vector<std::pair<float, float>> clip_corners(const ofd::ClipItem& clip) {
  std::vector<std::pair<float, float>> corners;
  if (clip.segs.size() != 5 || clip.segs[4].kind != ofd::PathSeg::Kind::Close) {
    return corners;
  }
  for (std::size_t index = 0; index < 4; ++index) {
    corners.emplace_back(clip.segs[index].x[0], clip.segs[index].x[1]);
  }
  return corners;
}

}  // namespace test
