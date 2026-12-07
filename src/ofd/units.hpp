#pragma once

// Unit conversion between the millimetres OFD writes and the DIPs the display list and
// every layer above it work in. One DIP is 1/96 inch, so a page a document calls
// 210 mm wide is 793.7 DIP wide whatever the output device's real size.

namespace ofd {

inline constexpr float kDipPerMm = 96.0f / 25.4f;

inline constexpr float mm_to_dip(float mm) noexcept { return mm * kDipPerMm; }

// A point is 1/72 inch where a DIP is 1/96, so three DIPs are two points. The document API reports
// a page's size in points, the unit pdfium reports one in, and lays the page out in DIP.
inline constexpr float kPtPerDip = 72.0f / 96.0f;

inline constexpr float dip_to_pt(float dip) noexcept { return dip * kPtPerDip; }

}  // namespace ofd
