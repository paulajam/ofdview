#pragma once

// The style a font's name declares, and the installed family that stands in for it.
//
// A document names the face it was written with -- "方正小标宋简体", "黑体", "楷体_GB2312" -- and
// the machine reading it usually has none of them. Left to the system fallback chain, every one
// of those names resolves to the same sans face, so a title set in a Song face comes out in a
// Hei one: the right layout in the wrong letterform. The chain has no knob for style, but the
// name says which style was meant, so the name is what this reads.

#include <string>
#include <string_view>
#include <vector>

namespace ofd::render {

// The installed family that matches the style `requested` names -- SimSun for a Song, KaiTi for
// a Kai, FangSong for a FangSong, Microsoft YaHei for a Hei -- or an empty string when the name
// declares no style this table knows, which leaves the choice to the system chain.
std::string style_stand_in(std::string_view requested);

// The installed families to try in place of a document's own, in the order to try them, from the
// `FixedWidth` and `Serif` a font resource declares (表 44, "用于匹配替代字型"): an invoice's
// fixed-width amount column read in a proportional face loses its alignment. Empty when the
// document said neither, which leaves the choice to the chain.
std::vector<std::string> style_substitutes(bool fixed_width, bool serif);

}  // namespace ofd::render
