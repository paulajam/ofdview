#pragma once

// The OFD package layer: the ZIP container, its entry list and the page list.
//
// open() reads OFD.xml, follows the first DocBody to its Document.xml and exposes the
// pages with the size declared in the document's PageArea. Nothing deeper is read up
// front: the declared PublicRes and DocumentRes are only resolved to their entry names,
// and both resource documents and the page contents are parsed on first use.
//
// Every parsed pugi::xml_document is owned by the Package, so a returned
// pugi::xml_node stays valid for as long as the Package lives and is not moved.

#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/types.hpp"
#include "ofd/zip.hpp"
#include "pugixml.hpp"

namespace ofd {

// Every failure of this layer, including a rejected ZIP container or a package entry
// that fails its CRC check.
struct PackageError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

class Package {
 public:
  // Reads the whole file into memory; throws PackageError when it cannot be read or is
  // not an OFD package.
  static Package open_file(const std::filesystem::path& path);

  // Takes ownership of the archive bytes; throws PackageError when they are not a ZIP
  // container, when OFD.xml or Document.xml is missing or not well formed, when
  // Document.xml declares a PhysicalBox that is not "x0 y0 x1 y1" or that covers no
  // area, or when a page has no usable BaseLoc.
  static Package open_bytes(std::vector<std::byte> bytes);

  // Move-only: the ZIP reader is a non-owning view of the bytes and the XML documents
  // are owned here, so a copy would either dangle or have to re-parse everything.
  Package(const Package&) = delete;
  Package& operator=(const Package&) = delete;
  Package(Package&&) = default;
  Package& operator=(Package&&) = default;

  // Page list in document order, sized from the Document.xml PageArea. A document
  // without a PageArea leaves both sizes at 0.
  const std::vector<PageInfo>& pages() const noexcept { return pages_; }

  // The `ofd:Document` element of Document.xml; never empty after a successful open.
  pugi::xml_node document() const noexcept;

  // The `ofd:Res` root of the document's PublicRes when Document.xml declares one, an
  // empty node otherwise: test it with .empty(). Parsed on first use and never throws,
  // so a declared PublicRes that is missing, corrupt or not well formed reads as absent
  // -- reporting it is the resource layer's job.
  pugi::xml_node public_res_xml() const noexcept;

  // Entry name of the document's PublicRes relative to the package root
  // ("Doc_0/Res/PublicRes.xml"), empty when Document.xml declares none. Present whether
  // or not that entry could be read: the resource layer resolves Font@BaseLoc against
  // this name's directory, as both live under the Res file.
  std::string_view public_res_entry() const noexcept { return public_res_entry_; }

  // Entry name of the document's DocumentRes relative to the package root, empty when
  // Document.xml declares none. Only the name is resolved here; the XML document is
  // read and parsed by the resource layer.
  std::string_view document_res_entry() const noexcept { return document_res_entry_; }

  // The `ofd:Page` root of one page's Content.xml, parsed on first use and cached.
  // Throws PackageError for an out-of-range index or an unreadable page.
  pugi::xml_node page_content_xml(std::size_t page0) const;

  // Raw bytes of one archive entry, named as in the archive
  // ("Doc_0/Pages/Page_0/Content.xml") and matched case-insensitively. Throws
  // PackageError when the entry is missing or fails its size or CRC check.
  std::vector<std::byte> read_entry(std::string_view name) const;

 private:
  explicit Package(std::unique_ptr<std::vector<std::byte>> bytes);

  void load();
  void load_xml(pugi::xml_document& out, std::string_view entry_name) const;
  void load_public_res() const noexcept;

  // The ZIP reader holds a span into these bytes, so the buffer lives behind a pointer:
  // moving the Package moves the pointer and leaves the span valid.
  std::unique_ptr<std::vector<std::byte>> bytes_;
  ZipArchive archive_;
  std::vector<PageInfo> pages_;
  pugi::xml_document document_;
  // The PublicRes and DocumentRes entries named by Document.xml, already resolved
  // against the document directory; empty when the document declares none.
  std::string public_res_entry_;
  std::string document_res_entry_;
  mutable std::optional<pugi::xml_document> public_res_;
  mutable bool public_res_tried_{false};
  mutable std::map<std::string, pugi::xml_document> page_docs_;
};

}  // namespace ofd
