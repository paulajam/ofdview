#include "render/backend.hpp"

#include <exception>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "render/d2d_backend.hpp"
#include "render/render_error.hpp"
#include "render/gdiplus/gdiplus_backend.hpp"

namespace ofd::render {
namespace {

// The probe create() consults, and nothing else: unset is the production behaviour.
BackendProbe backend_probe = nullptr;

std::unique_ptr<Backend> create_direct2d(std::string* error, bool* library_missing) {
  if (library_missing != nullptr) {
    *library_missing = false;
  }
  if (backend_probe != nullptr && !backend_probe(BackendKind::Direct2D)) {
    if (error != nullptr) {
      *error = "the direct2d backend is not available";
    }
    return nullptr;
  }
  try {
    return std::make_unique<D2dBackend>();
  } catch (const SystemLibraryMissing& missing) {
    // `d2d1.dll` or `DWrite.dll` is not on this machine: there is no Direct2D here to ask for,
    // which is a different answer from one that cannot be made.
    if (library_missing != nullptr) {
      *library_missing = true;
    }
    if (error != nullptr) {
      *error = std::string("the direct2d backend is not available: ") + missing.what();
    }
    return nullptr;
  } catch (const std::exception& failure) {
    if (error != nullptr) {
      *error = std::string("the direct2d backend could not be created: ") + failure.what();
    }
    return nullptr;
  }
}

std::unique_ptr<Backend> create_gdiplus(std::string* error) {
  if (backend_probe != nullptr && !backend_probe(BackendKind::GdiPlus)) {
    if (error != nullptr) {
      *error = "the gdiplus backend is not available";
    }
    return nullptr;
  }
  try {
    return std::make_unique<GdiPlusBackend>();
  } catch (const std::exception& failure) {
    if (error != nullptr) {
      *error = std::string("the gdiplus backend could not be created: ") + failure.what();
    }
    return nullptr;
  }
}

}  // namespace

std::string_view to_string(BackendKind kind) noexcept {
  switch (kind) {
    case BackendKind::Direct2D:
      return "direct2d";
    case BackendKind::GdiPlus:
      return "gdiplus";
  }
  // Every kind answers above; this is only here so the compiler is not asked whether a function
  // that switches on a kind returns.
  return "unknown";
}

void set_backend_probe_for_testing(BackendProbe probe) noexcept { backend_probe = probe; }

std::unique_ptr<Backend> create(BackendKind requested, bool allow_fallback, std::string* error) {
  if (error != nullptr) {
    error->clear();
  }
  switch (requested) {
    case BackendKind::Direct2D: {
      std::string direct2d_error;
      bool library_missing = false;
      if (std::unique_ptr<Backend> backend = create_direct2d(&direct2d_error, &library_missing)) {
        return backend;
      }
      // A machine without `d2d1.dll` or `DWrite.dll` has no Direct2D to give anyone: GDI+ is what
      // the document is shown through, and that is forced even for a request that named Direct2D
      // and allowed no fallback, because the alternative is not showing the document at all. A
      // Direct2D that is installed but cannot be made is the other case and keeps its refusal
      // below.
      if (!allow_fallback && !library_missing) {
        // A host that named Direct2D and allowed no fallback is told it cannot have it, rather
        // than quietly handed the other backend: what it asked for may be what it is required to
        // run.
        if (error != nullptr) {
          *error = std::move(direct2d_error);
        }
        return nullptr;
      }
      std::string gdiplus_error;
      if (std::unique_ptr<Backend> backend = create_gdiplus(&gdiplus_error)) {
        return backend;
      }
      if (error != nullptr) {
        *error = direct2d_error + "; " + gdiplus_error;
      }
      return nullptr;
    }
    case BackendKind::GdiPlus:
      // Only a fallback from Direct2D reaches GDI+; a host that named it gets it or nothing.
      return create_gdiplus(error);
  }
  return nullptr;
}

}  // namespace ofd::render
