#pragma once

// The errors the render layer throws. A rasteriser operation that fails is a `RenderError`; a
// machine that does not have the system DLL a backend is built on is the narrower
// `SystemLibraryMissing`, which the backend choice reads: it is not a page that cannot be drawn but
// a rasteriser this machine does not have, and the other backend can stand in for it.

#include <stdexcept>

namespace ofd::render {

// A backend operation failed: a factory that would not start, a surface that could not be made, a
// target that refused a draw. The control reports it to the host, which has nothing to retry with.
class RenderError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// The system DLL behind a backend is not installed -- `d2d1.dll`, `DWrite.dll` -- so that backend
// cannot be built on this machine at all. A separate type because the answer is different: the
// document is still shown, through the backend that does not need the missing DLL.
class SystemLibraryMissing : public RenderError {
 public:
  using RenderError::RenderError;
};

}  // namespace ofd::render
