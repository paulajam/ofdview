#include "ofd/signature.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "ofd/package.hpp"
#include "ofd/numbers.hpp"
#include "ofd/xml.hpp"
#include "ofd/zip.hpp"

namespace ofd {
namespace {

// Archive entry names arrive from XML as absolute-looking paths ("/Doc_0/Signs/...").
std::string_view without_leading_slashes(std::string_view name) {
  const std::size_t first = name.find_first_not_of("/\\");
  return first == std::string_view::npos ? std::string_view{} : name.substr(first);
}

std::uint16_t le16(std::span<const std::byte> bytes, std::size_t at) {
  if (at + 2 > bytes.size()) {
    return 0;
  }
  return static_cast<std::uint16_t>(static_cast<unsigned>(bytes[at]) |
                                    (static_cast<unsigned>(bytes[at + 1]) << 8));
}

std::uint32_t le32(std::span<const std::byte> bytes, std::size_t at) {
  if (at + 4 > bytes.size()) {
    return 0;
  }
  return static_cast<std::uint32_t>(bytes[at]) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

constexpr std::uint32_t kLocalHeaderSignature = 0x04034b50u;
constexpr std::uint32_t kEndOfDirectorySignature = 0x06054b50u;
constexpr std::size_t kEndOfDirectorySize = 22;
constexpr std::size_t kMaxCommentSize = 0xFFFFu;

// The size of the ZIP that starts at `start`, read from the end-of-directory record at its
// end. A signature file's been signed over, so the embedded package is followed by more
// DER: the record is what says where the archive stops.
std::optional<std::size_t> zip_size_at(std::span<const std::byte> bytes, std::size_t start) {
  if (bytes.size() < kEndOfDirectorySize || start > bytes.size() - kEndOfDirectorySize) {
    return std::nullopt;
  }
  const std::size_t lowest =
      bytes.size() > kEndOfDirectorySize + kMaxCommentSize
          ? bytes.size() - kEndOfDirectorySize - kMaxCommentSize
          : std::size_t{0};
  for (std::size_t at = bytes.size() - kEndOfDirectorySize + 1; at-- > lowest;) {
    if (le32(bytes, at) != kEndOfDirectorySignature) {
      continue;
    }
    const std::size_t size = at + kEndOfDirectorySize + le16(bytes, at + 20);
    if (at < start || size > bytes.size()) {
      continue;
    }
    return size - start;
  }
  return std::nullopt;
}

// The seal's own OFD package, wherever the signature's DER happens to hold it. The seal is
// a ZIP whose first entry is the usual one, so the local header signature is what finds it;
// a candidate only counts when the archive opens and holds an OFD.xml.
std::vector<std::byte> embedded_package(std::span<const std::byte> signed_value) {
  for (std::size_t at = 0; at + 4 <= signed_value.size(); ++at) {
    if (le32(signed_value, at) != kLocalHeaderSignature) {
      continue;
    }
    const std::optional<std::size_t> size = zip_size_at(signed_value, at);
    if (!size) {
      continue;
    }
    const std::span<const std::byte> candidate = signed_value.subspan(at, *size);
    try {
      const ZipArchive archive = ZipArchive::open(candidate);
      if (archive.find("OFD.xml") == nullptr) {
        continue;
      }
    } catch (const ZipError&) {
      continue;
    }
    return std::vector<std::byte>(candidate.begin(), candidate.end());
  }
  return {};
}

// One signature document: the stamps it declares, each carrying the seal it found.
void append_signature(const Package& package, std::string_view entry,
                      std::vector<SealStamp>& out) {
  pugi::xml_document signature;
  try {
    const std::vector<std::byte> bytes = package.read_entry_cached(entry);
    if (!xml::load(signature, bytes, nullptr)) {
      return;
    }
  } catch (const PackageError&) {
    return;
  }
  const pugi::xml_node root = xml::child(signature, xml::kOfdNs, "Signature");
  if (!root) {
    return;
  }
  const pugi::xml_node signed_info = xml::child(root, xml::kOfdNs, "SignedInfo");
  if (!signed_info) {
    return;
  }

  // The artwork is one package for the whole signature, shared by every stamp it declares.
  std::vector<std::byte> seal;
  const std::string signed_value_entry(without_leading_slashes(
      xml::text(xml::child(root, xml::kOfdNs, "SignedValue"))));
  if (!signed_value_entry.empty()) {
    try {
      const std::vector<std::byte> bytes = package.read_entry_cached(signed_value_entry);
      seal = embedded_package(bytes);
    } catch (const PackageError&) {
      seal.clear();
    }
  }

  for (const pugi::xml_node annot : xml::children(signed_info, xml::kOfdNs, "StampAnnot")) {
    SealStamp stamp;
    stamp.page_id = std::string(xml::attr(annot, "PageRef").value_or(""));
    const std::string boundary(xml::attr(annot, "Boundary").value_or(""));
    std::vector<float> box;
    if (!parse_real_list(boundary, box) || box.size() != std::size_t{4}) {
      continue;
    }
    stamp.boundary = BBox{box[0], box[1], box[2], box[3]};
    if (!(stamp.boundary.w > 0.0f) || !(stamp.boundary.h > 0.0f)) {
      continue;
    }
    stamp.package = seal;
    out.push_back(std::move(stamp));
  }
}

}  // namespace

std::vector<SealStamp> read_seals(const Package& package) {
  std::vector<SealStamp> stamps;
  const std::string signatures_entry(without_leading_slashes(package.signatures_entry()));
  if (signatures_entry.empty()) {
    return stamps;
  }

  pugi::xml_document signatures;
  try {
    const std::vector<std::byte> bytes = package.read_entry_cached(signatures_entry);
    if (!xml::load(signatures, bytes, nullptr)) {
      return stamps;
    }
  } catch (const PackageError&) {
    return stamps;
  }
  const pugi::xml_node root = xml::child(signatures, xml::kOfdNs, "Signatures");
  if (!root) {
    return stamps;
  }
  for (const pugi::xml_node signature : xml::children(root, xml::kOfdNs, "Signature")) {
    const std::string entry(without_leading_slashes(
        xml::attr(signature, "BaseLoc").value_or("")));
    if (entry.empty()) {
      continue;
    }
    append_signature(package, entry, stamps);
  }
  return stamps;
}

}  // namespace ofd
