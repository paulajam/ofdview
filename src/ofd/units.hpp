#pragma once

// Unit conversion between the millimetres OFD writes and the DIPs the display list and
// every layer above it work in. One DIP is 1/96 inch, so a page a document calls
// 210 mm wide is 793.7 DIP wide whatever the output device's real size.

namespace ofd {

inline constexpr float kDipPerMm = 96.0f / 25.4f;

inline constexpr float mm_to_dip(float mm) noexcept { return mm * kDipPerMm; }

}  // namespace ofd
