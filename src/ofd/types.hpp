#pragma once

// Small value types shared by the OFD layers, deliberately free of any platform
// dependency so src/ofd stays portable.

#include <string>

namespace ofd {

// Axis-aligned box in millimetres, the unit OFD uses for page geometry. `w` and `h` are the
// width and height: ST_Box is "x y w h" (表 2), not two corners.
struct BBox {
  float x{0};
  float y{0};
  float w{0};
  float h{0};
};

// One point in millimetres, the schema's ST_Pos: an x and a y, space-separated in the file.
struct Pos {
  float x{0};
  float y{0};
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

// The stroke's end-cap and corner styles, OFD's `Cap` and `Join`. Shared by the content model
// (which reads them from a graphic unit or from the draw parameter it stands on) and the display
// list (which carries them to the renderer), so the two cannot disagree on the spelling.
enum class CapStyle { Butt, Round, Square };
enum class JoinStyle { Miter, Round, Bevel };

// Where a layer or a template paints. GB/T 33190-2016's rendering order (图16) is Background,
// then Body, then Foreground, and a template of one kind paints beneath the layer of that kind.
enum class PaintOrder { Background, Body, Foreground };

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
