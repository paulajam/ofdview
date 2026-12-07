#include "doc/doc_core.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <utility>

#include "ofd/path.hpp"
#include "ofd/units.hpp"

namespace ofd::doc {
namespace {

// The page cache's bound, the same three the control keeps: enough that drawing the page on show
// and asking its size afterwards pays for one layout, small enough that a document is not held
// open in display lists.
constexpr std::size_t kPageCacheLimit = 3;

// The document's bytes, because Package::open_file reports "cannot read the file" and "read it, and
// it is not a package" with the same exception and the two are different answers to a caller.
std::vector<std::byte> read_document(const std::wstring& path) {
  const std::filesystem::path file_path(path);
  // UTF-8 in the message, like the C API's last error: the ANSI conversion
  // std::filesystem::path::string() does throws for a name outside the host's code page, and a
  // message about a file that could not be read is no place to throw.
  const std::string name = detail::utf8_path(file_path);
  std::ifstream file(file_path, std::ios::binary);
  if (!file) {
    throw DocOpenError("the document could not be opened: \"" + name + '"');
  }
  file.seekg(0, std::ios::end);
  const std::streamoff size = file.tellg();
  if (size < 0) {
    throw DocOpenError("the size of the document could not be determined: \"" + name + '"');
  }
  file.seekg(0, std::ios::beg);

  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  if (size > 0) {
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    if (!file) {
      throw DocOpenError("the document could not be read: \"" + name + '"');
    }
  }
  return bytes;
}

}  // namespace

DocCore::DocCore(Package package, ResourceSet resources, SealSet seals,
                 std::unique_ptr<render::Backend> backend)
    : package_(std::move(package)),
      resources_(std::move(resources)),
      seals_(std::move(seals)),
      backend_(std::move(backend)) {}

DocCore::~DocCore() = default;

std::unique_ptr<DocCore> DocCore::open_path(const std::wstring& path,
                                            const BackendRequest& request) {
  return open_memory(read_document(path), request);
}

std::unique_ptr<DocCore> DocCore::open_memory(std::vector<std::byte> bytes,
                                             const BackendRequest& request) {
  Package package = Package::open_bytes(std::move(bytes));
  ResourceSet resources = load_resources(package);
  SealSet seals = load_seals(package);
  // After the package, so a document that is not a package fails for that reason rather than for a
  // rasteriser it would never have drawn with. The backend is made before the document is handed
  // out: a machine with neither rasteriser has no document to give, and saying so now is the same
  // answer the control gives when it cannot be created.
  std::string error;
  std::unique_ptr<render::Backend> backend =
      render::create(request.kind, request.allow_fallback, &error);
  if (backend == nullptr) {
    throw BackendUnavailable(error.empty() ? "no graphics backend is available" : error);
  }
  return std::unique_ptr<DocCore>(
      new DocCore(std::move(package), std::move(resources), std::move(seals), std::move(backend)));
}

int DocCore::page_count() const noexcept { return static_cast<int>(package_.pages().size()); }

render::BackendKind DocCore::backend_kind() const noexcept { return backend_->kind(); }

const DocCore::CachedPage* DocCore::cached_page(int index0) const noexcept {
  for (const CachedPage& cached : cache_) {
    if (cached.index == index0) {
      return &cached;
    }
  }
  return nullptr;
}

const DisplayList& DocCore::page_list(int index0, std::string* report) {
  if (report != nullptr) {
    report->clear();
  }
  if (index0 < 0 || index0 >= page_count()) {
    throw std::out_of_range("page index out of range");
  }
  if (const CachedPage* const cached = cached_page(index0)) {
    if (report != nullptr) {
      *report = cached->report;
    }
    return cached->list;
  }

  std::string message;
  DisplayList list = lay_out_page(package_, resources_, seals_, index0, &message);
  if (cache_.size() >= kPageCacheLimit) {
    cache_.erase(cache_.begin());
  }
  cache_.push_back(CachedPage{index0, std::move(message), std::move(list)});
  if (report != nullptr) {
    *report = cache_.back().report;
  }
  return cache_.back().list;
}

void DocCore::page_size_pt(int index0, double* width_pt, double* height_pt) {
  const DisplayList& list = page_list(index0);
  if (width_pt != nullptr) {
    *width_pt = static_cast<double>(dip_to_pt(list.width_dip));
  }
  if (height_pt != nullptr) {
    *height_pt = static_cast<double>(dip_to_pt(list.height_dip));
  }
}

}  // namespace ofd::doc
