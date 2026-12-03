#pragma once

// OFD path data: the `Data` attribute of an `ofd:PathObject` parsed into the display
// list's segment chain. Coordinates stay in the object's own millimetres -- the layout
// pass converts them to DIP and hands the object's CTM to the renderer separately -- so
// this header knows nothing about units, pages or resources.

#include <string_view>
#include <vector>

#include "ofd/display_list.hpp"

namespace ofd {

// Parses one OFD `Data` string into segments, in the order the data writes them.
//
// The syntax is SVG path data with OFD's operator set: `M x y`, `L x y`, `H x`, `V y`,
// `C x1 y1 x2 y2 x y`, `B x1 y1 x2 y2 x y` (the same cubic in OFD's spelling),
// `A rx ry rotation large-arc sweep x y` and `Z`. A coordinate pair that follows an `M`
// starts a `LineTo`, as in SVG, and an operator repeats while more groups of its own
// length follow it. `Z` closes the subpath and returns the pen to where that subpath
// started, so `M 10 10 L 20 30 Z H 5` draws its horizontal line from (10, 10). `A` becomes
// cubic Beziers of at most a quarter turn each, because the display list has no arc
// segment; a radius that underflows the arc arithmetic becomes the straight chord.
//
// Parsing never throws and never rejects the whole string: a character that is neither
// an operator nor a number is skipped, a group with fewer numbers than its operator needs
// (or one cut short by the next operator) is dropped, and an operator this viewer does
// not implement is skipped together with the numbers after it. Whatever parsed becomes
// the result, so one damaged number costs one segment of one object.
std::vector<PathSeg> parse_path_data(std::string_view data);

}  // namespace ofd
