#pragma once

// Shared test fixtures: byte-view helpers, throw probes and a minimal stored-only
// ZIP writer used by every test that needs an archive.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ofd::test {

inline std::span<const std::byte> as_bytes(std::string_view s) {
  return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
}

template <std::size_t N>
std::span<const std::byte> as_bytes(const std::uint8_t (&a)[N]) {
  return {reinterpret_cast<const std::byte*>(a), N};
}

// Reinterprets raw bytes as text so CHECK_EQ can compare std::string values.
inline std::string as_string(std::span<const std::byte> bytes) {
  if (bytes.empty()) {
    return {};
  }
  return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

// Copies a byte range into an owned vector, for tests that must corrupt it.
inline std::vector<std::byte> copy_bytes(std::span<const std::byte> bytes) {
  return {bytes.begin(), bytes.end()};
}

// True when `fn` throws exactly Error (or a class derived from it); any other
// exception type counts as a failure rather than being reported as success.
template <typename Error, typename Fn>
bool throws(Fn&& fn) {
  try {
    fn();
  } catch (const Error&) {
    return true;
  } catch (...) {
    return false;
  }
  return false;
}

// Builds a ZIP archive in memory from unsorted, uncompressed ("stored") entries.
// add() appends the local header and payload immediately, finish() appends the
// central directory and the end-of-central-directory record. The writer is a
// test fixture: it produces no ZIP64 records, no extra fields and no compression.
class ZipWriter {
 public:
  void add(std::string name, std::string_view data);

  // Returns the complete archive. Calling finish() twice yields the same bytes.
  std::vector<std::byte> finish();

 private:
  struct Record {
    std::string name;
    std::uint32_t crc32;
    std::uint32_t size;
    std::uint32_t local_offset;
  };

  std::vector<std::byte> local_headers_and_data_;
  std::vector<Record> records_;
};

// Builds a whole OFD package: OFD.xml naming Doc_0/Document.xml, that document with
// `page_count` pages (IDs "1".."page_count") sharing one w_mm x h_mm PageArea, and one
// Doc_0/Pages/Page_<n>/Content.xml per page. Each page content carries the same
// PhysicalBox and an empty Content, which is all a package level test needs.
std::vector<std::byte> make_minimal_ofd(int page_count, float w_mm, float h_mm);

}  // namespace ofd::test
