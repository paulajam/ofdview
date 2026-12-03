#include "ofd/package.hpp"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/xml.hpp"

namespace ofd {
namespace {

// Parses a whitespace-separated list of numbers; false when a token is not a number.
bool parse_real_list(const std::string& text, std::vector<float>& out) {
  out.clear();
  const char* cursor = text.c_str();
  while (*cursor != '\0') {
    if (std::isspace(static_cast<unsigned char>(*cursor)) != 0) {
      ++cursor;
      continue;
    }
    char* next = nullptr;
    const float value = std::strtof(cursor, &next);
    if (next == cursor) {
      return false;
    }
    out.push_back(value);
    cursor = next;
  }
  return true;
}

// Resolves `name` against the package-relative directory `dir`; a leading separator
// means the archive root. ZIP entry names always use '/', but some producers write '\'
// inside a BaseLoc, so separators are normalised here.
std::string package_path(std::string_view dir, std::string_view name) {
  std::string path;
  if (!name.empty() && name.front() != '/' && name.front() != '\\') {
    path.assign(dir);
    if (!path.empty() && path.back() != '/') {
      path.push_back('/');
    }
  }
  path.append(name);

  for (char& ch : path) {
    if (ch == '\\') {
      ch = '/';
    }
  }
  const std::size_t first = path.find_first_not_of('/');
  return first == std::string::npos ? std::string() : path.substr(first);
}

// Directory part of an entry name, without the separator: "Doc_0/Document.xml" -> "Doc_0".
std::string parent_dir(std::string_view entry_name) {
  const std::size_t slash = entry_name.rfind('/');
  return slash == std::string_view::npos ? std::string() : std::string(entry_name.substr(0, slash));
}

// Entry name of one CommonData resource reference (`ofd:PublicRes` or `ofd:DocumentRes`):
// its entry name is relative to its BaseLoc, which is itself relative to the document
// directory. Empty when the document declares no such resource or names it with an
// empty entry name, either of which merely leaves the resource absent.
std::string res_entry(pugi::xml_node common_data, std::string_view element,
                      std::string_view doc_dir) {
  const pugi::xml_node res = xml::child(common_data, xml::kOfdNs, element);
  if (!res) {
    return {};
  }
  const std::string name = xml::text(res);
  if (name.empty()) {
    return {};
  }
  return package_path(package_path(doc_dir, xml::attr(res, "BaseLoc").value_or("")), name);
}

// The `ofd:Page` root of a page content document, which is the only shape the later
// layers accept.
pugi::xml_node page_root(pugi::xml_document& doc, std::string_view entry_name) {
  const pugi::xml_node root = xml::child(doc, xml::kOfdNs, "Page");
  if (!root) {
    throw PackageError("OFD package: " + std::string(entry_name) + " has no ofd:Page root");
  }
  return root;
}

}  // namespace

Package::Package(std::unique_ptr<std::vector<std::byte>> bytes)
    : bytes_(std::move(bytes)), archive_(ZipArchive::open(*bytes_)) {}

Package Package::open_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    throw PackageError("OFD package: cannot open \"" + path.string() + "\"");
  }
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  if (size < 0) {
    throw PackageError("OFD package: cannot determine the size of \"" + path.string() + "\"");
  }
  in.seekg(0, std::ios::beg);

  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  if (size > 0) {
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    if (!in) {
      throw PackageError("OFD package: cannot read \"" + path.string() + "\"");
    }
  }
  return open_bytes(std::move(bytes));
}

Package Package::open_bytes(std::vector<std::byte> bytes) {
  std::unique_ptr<std::vector<std::byte>> owned =
      std::make_unique<std::vector<std::byte>>(std::move(bytes));
  try {
    Package package(std::move(owned));
    package.load();
    return package;
  } catch (const ZipError& error) {
    throw PackageError(std::string("OFD package: ") + error.what());
  }
}

pugi::xml_node Package::document() const noexcept {
  return xml::child(document_, xml::kOfdNs, "Document");
}

pugi::xml_node Package::public_res_xml() const noexcept {
  load_public_res();
  if (!public_res_) {
    return pugi::xml_node();
  }
  return xml::child(*public_res_, xml::kOfdNs, "Res");
}

void Package::load_public_res() const noexcept {
  if (public_res_tried_) {
    return;
  }
  // Set before parsing, so a failed attempt is not repeated on the next call.
  public_res_tried_ = true;
  if (public_res_entry_.empty()) {
    return;
  }
  try {
    pugi::xml_document doc;
    load_xml(doc, public_res_entry_);
    if (xml::child(doc, xml::kOfdNs, "Res")) {
      public_res_.emplace(std::move(doc));
    }
  } catch (const PackageError&) {
    // A resource this layer does not owe: public_res_xml() reports it as absent.
  }
}

pugi::xml_node Package::page_content_xml(std::size_t page0) const {
  if (page0 >= pages_.size()) {
    throw PackageError("OFD package: page " + std::to_string(page0) + " is out of range (" +
                       std::to_string(pages_.size()) + " pages)");
  }
  const std::string& entry_name = pages_[page0].base_loc;
  const std::map<std::string, pugi::xml_document>::iterator cached = page_docs_.find(entry_name);
  if (cached != page_docs_.end()) {
    return page_root(cached->second, entry_name);
  }

  pugi::xml_document doc;
  load_xml(doc, entry_name);
  const std::map<std::string, pugi::xml_document>::iterator added =
      page_docs_.emplace(entry_name, std::move(doc)).first;
  return page_root(added->second, entry_name);
}

std::vector<std::byte> Package::read_entry(std::string_view name) const {
  const ZipEntry* const entry = archive_.find(name);
  if (entry == nullptr) {
    throw PackageError("OFD package: no entry named \"" + std::string(name) + "\"");
  }
  try {
    return archive_.extract(*entry);
  } catch (const ZipError& error) {
    throw PackageError("OFD package: entry \"" + std::string(name) + "\" is corrupt: " +
                       error.what());
  }
}

void Package::load() {
  pugi::xml_document ofd_doc;
  load_xml(ofd_doc, "OFD.xml");

  const pugi::xml_node ofd_root = xml::child(ofd_doc, xml::kOfdNs, "OFD");
  if (!ofd_root) {
    throw PackageError("OFD package: OFD.xml has no ofd:OFD root");
  }
  // A package may hold several documents; this layer opens the first ofd:DocBody and
  // leaves the rest unread.
  const pugi::xml_node body = xml::child(ofd_root, xml::kOfdNs, "DocBody");
  if (!body) {
    throw PackageError("OFD package: OFD.xml has no ofd:DocBody");
  }
  const std::string doc_root = xml::text(xml::child(body, xml::kOfdNs, "DocRoot"));
  if (doc_root.empty()) {
    throw PackageError("OFD package: OFD.xml ofd:DocBody has no ofd:DocRoot");
  }

  const std::string document_entry = package_path(std::string_view{}, doc_root);
  load_xml(document_, document_entry);
  const pugi::xml_node document_root = xml::child(document_, xml::kOfdNs, "Document");
  if (!document_root) {
    throw PackageError("OFD package: " + document_entry + " has no ofd:Document root");
  }

  // PageArea holds the document-wide page size. The PhysicalBox is "x0 y0 x1 y1" and
  // the size is its extent; a document without one leaves every page at 0 x 0.
  float width_mm = 0.0f;
  float height_mm = 0.0f;
  const pugi::xml_node common_data = xml::child(document_root, xml::kOfdNs, "CommonData");
  const pugi::xml_node physical_box = xml::child(
      xml::child(common_data, xml::kOfdNs, "PageArea"), xml::kOfdNs, "PhysicalBox");
  if (physical_box) {
    std::vector<float> box;
    if (!parse_real_list(xml::text(physical_box), box) || box.size() != std::size_t{4}) {
      throw PackageError("OFD package: " + document_entry +
                         " ofd:PhysicalBox is not \"x0 y0 x1 y1\"");
    }
    width_mm = box[2] - box[0];
    height_mm = box[3] - box[1];
  }

  const std::string doc_dir = parent_dir(document_entry);
  const pugi::xml_node pages = xml::child(document_root, xml::kOfdNs, "Pages");
  for (const pugi::xml_node page : xml::children(pages, xml::kOfdNs, "Page")) {
    // BaseLoc is the only thing that locates a page's content, so a page without one
    // cannot be opened at all: reject the package instead of listing a dead page.
    const std::string base_loc(xml::attr(page, "BaseLoc").value_or(""));
    if (base_loc.empty()) {
      throw PackageError("OFD package: " + document_entry + " has a page without BaseLoc");
    }
    PageInfo info;
    info.id = std::string(xml::attr(page, "ID").value_or(""));
    info.base_loc = package_path(doc_dir, base_loc);
    info.width_mm = width_mm;
    info.height_mm = height_mm;
    pages_.push_back(std::move(info));
  }

  // PublicRes and DocumentRes are reachable from the document alone. Only their entry
  // names are resolved here: parsing resources is the resource layer's job, and doing it
  // now would make a broken resource fatal to opening the package.
  public_res_entry_ = res_entry(common_data, "PublicRes", doc_dir);
  document_res_entry_ = res_entry(common_data, "DocumentRes", doc_dir);
}

void Package::load_xml(pugi::xml_document& out, std::string_view entry_name) const {
  const std::vector<std::byte> bytes = read_entry(entry_name);
  if (!xml::load(out, bytes, nullptr)) {
    throw PackageError("OFD package: " + std::string(entry_name) + " is not well-formed XML");
  }
}

}  // namespace ofd
