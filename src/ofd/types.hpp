#pragma once

// Small value types shared by the OFD layers, deliberately free of any platform
// dependency so src/ofd stays portable.

#include <string>

namespace ofd {

// Axis-aligned box in millimetres, the unit OFD uses for page geometry.
struct BBox {
  float x{0};
  float y{0};
  float w{0};
  float h{0};
};

// An OFD transformation matrix in the order the files store it (a b c d e f), mapping
// (x, y) to (a*x + c*y + e, b*x + d*y + f). The identity is the default.
struct Matrix {
  float a{1};
  float b{0};
  float c{0};
  float d{1};
  float e{0};
  float f{0};
};

// One page of the document, in document order. `base_loc` is already resolved against
// the document directory, so it is a full archive entry name. The size is the
// Document.xml PageArea, which OFD defines once per document.
struct PageInfo {
  std::string id;
  std::string base_loc;
  float width_mm{0};
  float height_mm{0};
};

}  // namespace ofd
