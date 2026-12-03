#pragma once

// Colour conversion: an OFD content colour becomes the packed 32-bit word the display
// list carries. The conversion is deliberately naive -- no ICC profile is applied --
// which is what OFD viewers conventionally do and what keeps this layer dependency-free.

#include <cstdint>

#include "ofd/content.hpp"

namespace ofd {

// Packs `c` into the 0xAARRGGBB word the display list carries: alpha in the top byte,
// then red, green and blue. As a little-endian 32-bit word those bytes come out B, G, R,
// A -- the 32bppPBGRA layout a Direct2D or WIC surface expects, which is what the name
// means. Opaque red is 0xFFFF0000, opaque blue 0xFF0000FF, half-transparent black
// 0x80000000.
//
// Every component is clamped to [0,1] before it is scaled, so a damaged document that
// writes a negative or absurd value still yields a legal colour instead of a wrapped
// channel.
//
// Gray repeats its single component on all three channels. CMYK uses the naive
// r = 1 - min(1, c + k), and the colour's own alpha becomes the A channel.
std::uint32_t to_bgra(const Color& c);

}  // namespace ofd
