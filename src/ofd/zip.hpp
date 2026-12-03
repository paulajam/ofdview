#pragma once

// Hardened ZIP reader for the OFD package format.
//
// open() parses the end-of-central-directory record and the central directory of
// a whole in-memory archive and refuses anything a hostile file could use against
// us: ZIP64 markers, multi-disk layouts, encrypted or unknown-method entries,
// parent-directory names, and entries that declare more output than
// kInflateMaxOutput. A local header is *not* looked at here: its offset comes from
// the directory unread, and extract() is what checks that the offset is inside the
// archive, that the header and its name match the directory record, and that the
// payload is where the header says. extract() then inflates a method 8 payload
// through the bounded inflate wrapper and verifies both the size and the CRC32, so
// a corrupt entry throws ZipError instead of handing back wrong bytes.
//
// The span passed to open() must outlive the archive: entry payloads are read from
// it on demand rather than copied up front.

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace ofd {

struct ZipError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

struct ZipEntry {
  std::string name;
  std::uint32_t crc32;
  std::uint64_t compressed_size;
  std::uint64_t uncompressed_size;
  std::uint64_t local_offset;
  std::uint16_t method;
};

class ZipArchive {
 public:
  // Parses the directory of `bytes`; throws ZipError when the archive is
  // malformed or uses a feature this reader does not support.
  static ZipArchive open(std::span<const std::byte> bytes);

  const std::vector<ZipEntry>& entries() const noexcept { return entries_; }

  // Case-insensitive (ASCII) lookup that returns the first matching entry, so a
  // duplicate name always resolves to the same record. nullptr when absent.
  const ZipEntry* find(std::string_view name) const noexcept;

  // Returns the uncompressed contents of `e`, verifying the recorded size and
  // CRC32. Throws ZipError when the entry is inconsistent with the archive.
  std::vector<std::byte> extract(const ZipEntry& e) const;

 private:
  std::span<const std::byte> bytes_;
  std::vector<ZipEntry> entries_;
};

}  // namespace ofd
