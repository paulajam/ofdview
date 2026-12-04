#include "ofd/package.hpp"

#include "ofd/numbers.hpp"

#include <cctype>
#include <charconv>
#include <cmath>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "ofd/path.hpp"
#include "ofd/xml.hpp"

namespace ofd {
namespace {

using detail::package_path;
using detail::parent_dir;

// Parses a whitespace-separated list of finite numbers; false -- with `out` left empty -- when a
// token is not a number. std::from_chars reads the same way in every locale, unlike std::strtof,
// which reads the decimal separator of the host's C locale: a host that set LC_ALL to a
// comma-decimal locale would read "210.5" as 210 and leave the rest of the box unread. It also
// accepts the "nan" and "inf" spellings, which are not lengths, so they are refused here.

// Entry names of every `CommonData` resource reference (`ofd:PublicRes` or
// `ofd:DocumentRes`), in document order: an entry's name is relative to its BaseLoc, which is
// itself relative to the document directory. A reference with no name is skipped, which merely
// leaves that resource absent.
std::vector<std::string> res_entries(pugi::xml_node common_data, std::string_view element,
                                    std::string_view doc_dir) {
  std::vector<std::string> entries;
  for (const pugi::xml_node res : xml::children(common_data, xml::kOfdNs, element)) {
    const std::string name = xml::text(res);
    if (name.empty()) {
      continue;
    }
    // The entry name is relative to the resource's own BaseLoc, which is itself relative to
    // the document directory. A document is free to leave the BaseLoc out -- a real
    // e-invoice writes `<ofd:DocumentRes>DocumentRes.xml</ofd:DocumentRes>` -- and then the
    // name is relative to the document directory directly.
    const std::string base_loc(xml::attr(res, "BaseLoc").value_or(""));
    const std::string dir = base_loc.empty() ? std::string(doc_dir) : package_path(doc_dir, base_loc);
    entries.push_back(package_path(dir, name));
  }
  return entries;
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
    throw PackageError("OFD package: cannot open \"" + detail::utf8_path(path) + "\"");
  }
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  if (size < 0) {
    throw PackageError("OFD package: cannot determine the size of \"" +
                       detail::utf8_path(path) + "\"");
  }
  in.seekg(0, std::ios::beg);

  std::vector<std::byte> bytes(static_cast<std::size_t>(size));
  if (size > 0) {
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    if (!in) {
      throw PackageError("OFD package: cannot read \"" + detail::utf8_path(path) + "\"");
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

std::string_view Package::public_res_entry() const noexcept {
  return public_res_entries_.empty() ? std::string_view{}
                                     : std::string_view(public_res_entries_.front());
}

std::string_view Package::document_res_entry() const noexcept {
  return document_res_entries_.empty() ? std::string_view{}
                                       : std::string_view(document_res_entries_.front());
}

void Package::load_public_res() const noexcept {
  if (public_res_tried_) {
    return;
  }
  // Set before parsing, so a failed attempt is not repeated on the next call.
  public_res_tried_ = true;
  if (public_res_entries_.empty()) {
    return;
  }
  try {
    pugi::xml_document doc;
    load_xml(doc, public_res_entries_.front());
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
  return page_root(content_document(entry_name), entry_name);
}

std::string_view Package::template_page_entry(std::string_view id) const {
  const auto found = template_entries_.find(std::string(id));
  return found == template_entries_.end() ? std::string_view{} : std::string_view(found->second);
}

pugi::xml_node Package::template_page_xml(std::string_view id) const {
  const std::string entry(template_page_entry(id));
  if (entry.empty()) {
    return pugi::xml_node();
  }
  // A template entry that is not an ofd:Page document paints nothing; parsing it is the
  // caller's job only when it is one, so the shape is checked here.
  return xml::child(content_document(entry), xml::kOfdNs, "Page");
}

pugi::xml_document& Package::content_document(std::string_view entry_name) const {
  const std::string name(entry_name);
  const std::map<std::string, pugi::xml_document>::iterator cached = page_docs_.find(name);
  if (cached != page_docs_.end()) {
    return cached->second;
  }

  pugi::xml_document doc;
  load_xml(doc, name);
  // The oldest document makes room for this one. The node handed back points into the
  // document kept here, so a caller holding one across another read may be holding a
  // document that has just been evicted: what is needed has to be copied while it is there.
  if (page_docs_.size() >= kPageDocCacheLimit) {
    page_docs_.erase(page_doc_order_.front());
    page_doc_order_.erase(page_doc_order_.begin());
  }
  const std::map<std::string, pugi::xml_document>::iterator inserted =
      page_docs_.emplace(name, std::move(doc)).first;
  page_doc_order_.push_back(name);
  return inserted->second;
}

std::vector<std::byte> Package::read_entry(std::string_view name) const {
  const ZipEntry* const entry = archive_.find(name);
  if (entry == nullptr) {
    throw PackageError("OFD package: no entry named \"" + std::string(name) + "\"");
  }
  try {
    std::vector<std::byte> bytes = archive_.extract(*entry);
    ++extract_count_;
    return bytes;
  } catch (const ZipError& error) {
    throw PackageError("OFD package: entry \"" + std::string(name) + "\" is corrupt: " +
                       error.what());
  }
}

std::vector<std::byte> Package::read_entry_cached(std::string_view name) const {
  const std::uint64_t tick = ++cache_tick_;
  for (CachedEntry& cached : entry_cache_) {
    if (cached.name == name) {
      cached.used = tick;
      return cached.bytes;
    }
  }

  std::vector<std::byte> bytes = read_entry(name);
  const std::size_t size = bytes.size();
  // An entry bigger than the whole budget is handed back uncached: keeping it would evict every
  // entry that does fit, for one nothing else shares the budget with.
  if (size > entry_cache_budget_) {
    return bytes;
  }
  while (!entry_cache_.empty() && cache_bytes_ + size > entry_cache_budget_) {
    std::size_t oldest = 0;
    for (std::size_t index = 1; index < entry_cache_.size(); ++index) {
      if (entry_cache_[index].used < entry_cache_[oldest].used) {
        oldest = index;
      }
    }
    cache_bytes_ -= entry_cache_[oldest].bytes.size();
    entry_cache_.erase(entry_cache_.begin() + static_cast<std::ptrdiff_t>(oldest));
  }
  cache_bytes_ += size;
  entry_cache_.push_back(CachedEntry{std::string(name), std::move(bytes), tick});
  return entry_cache_.back().bytes;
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
  // the size is its extent; a document without one leaves every page at 0 x 0, which the
  // page's own content box may still fill in.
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
    // The box is the page, so one that is present and covers no area describes a document with
    // nothing to show: rejecting it here is what keeps a zero or negative page size out of the
    // fit and the scroll arithmetic.
    if (!(width_mm > 0.0f) || !(height_mm > 0.0f)) {
      throw PackageError("OFD package: " + document_entry +
                         " ofd:PhysicalBox is empty or inverted");
    }
  }

  const std::string doc_dir = parent_dir(document_entry);
  // Template pages are named by ID from a page's ofd:Template, and their BaseLoc is resolved
  // against the document directory exactly like a page's. A declaration without an ID or a
  // BaseLoc names nothing a page can reference, so it is skipped rather than made fatal.
  for (const pugi::xml_node template_page :
       xml::children(common_data, xml::kOfdNs, "TemplatePage")) {
    const std::string id(xml::attr(template_page, "ID").value_or(""));
    const std::string base_loc(xml::attr(template_page, "BaseLoc").value_or(""));
    if (id.empty() || base_loc.empty()) {
      continue;
    }
    template_entries_.insert_or_assign(id, package_path(doc_dir, base_loc));
  }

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
  // now would make a broken resource fatal to opening the package. Both elements may repeat
  // -- a merged document declares one table per source -- so every reference is kept.
  public_res_entries_ = res_entries(common_data, "PublicRes", doc_dir);
  document_res_entries_ = res_entries(common_data, "DocumentRes", doc_dir);

  // OFD.xml names the signatures file in the DocBody, next to DocRoot. Its entry name is
  // relative to the package root, the way DocRoot itself is; a signature BaseLoc inside it
  // is relative to the package root too (real files write "/Doc_0/Signs/Sign_0/...").
  const std::string signatures = xml::text(xml::child(body, xml::kOfdNs, "Signatures"));
  if (!signatures.empty()) {
    signatures_entry_ = package_path(std::string_view{}, signatures);
  }
}

void Package::load_xml(pugi::xml_document& out, std::string_view entry_name) const {
  const std::vector<std::byte> bytes = read_entry(entry_name);
  if (!xml::load(out, bytes, nullptr)) {
    throw PackageError("OFD package: " + std::string(entry_name) + " is not well-formed XML");
  }
}

}  // namespace ofd
