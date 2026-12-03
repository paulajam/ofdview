#include "ofd_fixture.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/inflate.hpp"
#include "ofd/zip.hpp"
#include "test_framework.hpp"

using ofd::test::as_bytes;
using ofd::test::as_string;
using ofd::test::throws;

namespace {

// Task 2's fixed-Huffman stream: a bare DEFLATE payload, i.e. ZIP method 8 data.
constexpr std::uint8_t kDeflatedHello[]{
    0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x01};
constexpr std::string_view kHello = "hello hello hello hello";

constexpr std::uint32_t kLocalHeaderSignature = 0x04034B50;
constexpr std::uint32_t kCentralHeaderSignature = 0x02014B50;
constexpr std::uint32_t kEndOfCentralDirectorySignature = 0x06054B50;
constexpr std::size_t kLocalHeaderSize = 30;
constexpr std::size_t kCentralHeaderSize = 46;
constexpr std::size_t kEndOfCentralDirectorySize = 22;

std::uint16_t read_u16(std::span<const std::byte> bytes, std::size_t offset) {
  return static_cast<std::uint16_t>(std::to_integer<unsigned>(bytes[offset]) |
                                    (std::to_integer<unsigned>(bytes[offset + 1]) << 8));
}

std::uint32_t read_u32(std::span<const std::byte> bytes, std::size_t offset) {
  return static_cast<std::uint32_t>(read_u16(bytes, offset)) |
         (static_cast<std::uint32_t>(read_u16(bytes, offset + 2)) << 16);
}

void append_u16(std::vector<std::byte>& out, std::uint16_t value) {
  out.push_back(static_cast<std::byte>(value & 0xFFu));
  out.push_back(static_cast<std::byte>(value >> 8));
}

void append_u32(std::vector<std::byte>& out, std::uint32_t value) {
  append_u16(out, static_cast<std::uint16_t>(value & 0xFFFFu));
  append_u16(out, static_cast<std::uint16_t>(value >> 16));
}

void append_bytes(std::vector<std::byte>& out, std::span<const std::byte> bytes) {
  out.insert(out.end(), bytes.begin(), bytes.end());
}

void patch_u16(std::vector<std::byte>& bytes, std::size_t offset, std::uint16_t value) {
  bytes[offset] = static_cast<std::byte>(value & 0xFFu);
  bytes[offset + 1] = static_cast<std::byte>(value >> 8);
}

void patch_u32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value) {
  patch_u16(bytes, offset, static_cast<std::uint16_t>(value & 0xFFFFu));
  patch_u16(bytes, offset + 2, static_cast<std::uint16_t>(value >> 16));
}

std::size_t find_eocd(std::span<const std::byte> zip) {
  for (std::size_t pos = zip.size() - kEndOfCentralDirectorySize + 1; pos-- > 0;) {
    if (read_u32(zip, pos) == kEndOfCentralDirectorySignature) {
      return pos;
    }
  }
  return zip.size();
}

std::size_t central_directory_offset(std::span<const std::byte> zip) {
  return read_u32(zip, find_eocd(zip) + 16);
}

// Payload offset of the local header at `local_offset`: header, name, extra field.
std::size_t local_data_offset(std::span<const std::byte> zip, std::size_t local_offset) {
  const std::size_t name_length = read_u16(zip, local_offset + 26);
  const std::size_t extra_length = read_u16(zip, local_offset + 28);
  return local_offset + kLocalHeaderSize + name_length + extra_length;
}

// Builds a one-entry archive around an already compressed payload, so a test can
// hand the reader a method-8 entry or declare sizes that do not match the data.
std::vector<std::byte> make_single_entry_zip(std::string_view name,
                                             std::span<const std::byte> payload,
                                             std::uint16_t method, std::uint32_t crc,
                                             std::uint32_t uncompressed_size) {
  std::vector<std::byte> out;
  append_u32(out, kLocalHeaderSignature);
  append_u16(out, 20);  // version needed
  append_u16(out, 0);   // flags
  append_u16(out, method);
  append_u16(out, 0);  // modification time
  append_u16(out, 0);  // modification date
  append_u32(out, crc);
  append_u32(out, static_cast<std::uint32_t>(payload.size()));
  append_u32(out, uncompressed_size);
  append_u16(out, static_cast<std::uint16_t>(name.size()));
  append_u16(out, 0);  // extra field length
  append_bytes(out, as_bytes(name));
  append_bytes(out, payload);

  const std::size_t central_offset = out.size();
  append_u32(out, kCentralHeaderSignature);
  append_u16(out, 20);  // version made by
  append_u16(out, 20);  // version needed
  append_u16(out, 0);   // flags
  append_u16(out, method);
  append_u16(out, 0);  // modification time
  append_u16(out, 0);  // modification date
  append_u32(out, crc);
  append_u32(out, static_cast<std::uint32_t>(payload.size()));
  append_u32(out, uncompressed_size);
  append_u16(out, static_cast<std::uint16_t>(name.size()));
  append_u16(out, 0);  // extra field length
  append_u16(out, 0);  // comment length
  append_u16(out, 0);  // disk number start
  append_u16(out, 0);  // internal attributes
  append_u32(out, 0);  // external attributes
  append_u32(out, 0);  // local header offset
  append_bytes(out, as_bytes(name));

  const std::size_t central_size = out.size() - central_offset;
  append_u32(out, kEndOfCentralDirectorySignature);
  append_u16(out, 0);  // this disk number
  append_u16(out, 0);  // disk with the central directory
  append_u16(out, 1);
  append_u16(out, 1);
  append_u32(out, static_cast<std::uint32_t>(central_size));
  append_u32(out, static_cast<std::uint32_t>(central_offset));
  append_u16(out, 0);  // archive comment length
  return out;
}

}  // namespace

TEST(zip_roundtrip_two_entries) {
  ofd::test::ZipWriter writer;
  writer.add("OFD.xml", "<ofd:OFD/>");
  writer.add("Doc_0/Document.xml", "<ofd:Document/>");
  const std::vector<std::byte> zip = writer.finish();

  const ofd::ZipArchive archive = ofd::ZipArchive::open(zip);
  REQUIRE(archive.entries().size() == 2u);
  CHECK_EQ(archive.entries()[0].name, std::string("OFD.xml"));
  CHECK_EQ(archive.entries()[1].name, std::string("Doc_0/Document.xml"));
  CHECK_EQ(archive.entries()[0].method, std::uint16_t{0});
  CHECK_EQ(archive.entries()[0].uncompressed_size, std::uint64_t{10});
  CHECK_EQ(as_string(archive.extract(archive.entries()[0])), std::string("<ofd:OFD/>"));
  CHECK_EQ(as_string(archive.extract(archive.entries()[1])), std::string("<ofd:Document/>"));
}

TEST(zip_find_and_extract_deflated) {
  const std::vector<std::byte> zip = make_single_entry_zip(
      "Doc_0/Document.xml", as_bytes(kDeflatedHello), 8, ofd::crc32(as_bytes(kHello)),
      static_cast<std::uint32_t>(kHello.size()));
  const ofd::ZipArchive archive = ofd::ZipArchive::open(zip);

  const ofd::ZipEntry* entry = archive.find("Doc_0/Document.xml");
  REQUIRE(entry != nullptr);
  CHECK_EQ(entry->method, std::uint16_t{8});
  CHECK_EQ(entry->compressed_size, std::uint64_t{sizeof kDeflatedHello});
  CHECK_EQ(as_string(archive.extract(*entry)), std::string(kHello));
}

TEST(zip_single_entry_shared_header) {
  ofd::test::ZipWriter writer;
  writer.add("Doc_0/Document.xml", "first");
  writer.add("Doc_0/Document.xml", "second");
  const std::vector<std::byte> zip = writer.finish();

  const ofd::ZipArchive archive = ofd::ZipArchive::open(zip);
  REQUIRE(archive.entries().size() == 2u);
  CHECK(archive.entries()[0].crc32 != archive.entries()[1].crc32);

  // A duplicate name must resolve to the first record, not the last one.
  const ofd::ZipEntry* entry = archive.find("doc_0/document.xml");
  REQUIRE(entry != nullptr);
  CHECK_EQ(as_string(archive.extract(*entry)), std::string("first"));
}

TEST(zip_rejects_no_eocd) {
  std::vector<std::byte> junk(64);
  for (std::size_t index = 0; index < junk.size(); ++index) {
    junk[index] = static_cast<std::byte>(index);
  }
  CHECK(throws<ofd::ZipError>([&] { (void)ofd::ZipArchive::open(junk); }));

  // Fewer bytes than the end-of-central-directory record itself.
  CHECK(throws<ofd::ZipError>([&] { (void)ofd::ZipArchive::open(std::span<const std::byte>()); }));
}

TEST(zip_rejects_truncated_local_header) {
  ofd::test::ZipWriter writer;
  writer.add("OFD.xml", "<ofd:OFD/>");
  std::vector<std::byte> zip = writer.finish();

  // Point the central directory at a position where a 30-byte local header cannot
  // fit any more; the end-of-central-directory record stays intact.
  patch_u32(zip, central_directory_offset(zip) + 42, static_cast<std::uint32_t>(zip.size() - 10));
  const ofd::ZipArchive archive = ofd::ZipArchive::open(zip);

  const ofd::ZipEntry* entry = archive.find("OFD.xml");
  REQUIRE(entry != nullptr);
  CHECK(throws<ofd::ZipError>([&] { (void)archive.extract(*entry); }));
}

TEST(zip_rejects_crc_mismatch) {
  ofd::test::ZipWriter writer;
  writer.add("Doc_0/Document.xml", "payload");
  std::vector<std::byte> zip = writer.finish();

  const std::size_t data_offset = local_data_offset(zip, 0);
  zip[data_offset] = static_cast<std::byte>(std::to_integer<unsigned>(zip[data_offset]) ^ 0xFFu);
  const ofd::ZipArchive archive = ofd::ZipArchive::open(zip);

  const ofd::ZipEntry* entry = archive.find("Doc_0/Document.xml");
  REQUIRE(entry != nullptr);
  CHECK(throws<ofd::ZipError>([&] { (void)archive.extract(*entry); }));
}

TEST(zip_rejects_truncated_deflate_payload) {
  // The payload loses its end-of-block marker, so inflate fails; that failure has
  // to reach the caller as a ZipError like every other archive defect.
  const std::span<const std::byte> truncated = as_bytes(kDeflatedHello).first(8);
  const std::vector<std::byte> zip =
      make_single_entry_zip("Doc_0/Document.xml", truncated, 8, ofd::crc32(as_bytes(kHello)),
                            static_cast<std::uint32_t>(kHello.size()));
  const ofd::ZipArchive archive = ofd::ZipArchive::open(zip);

  const ofd::ZipEntry* entry = archive.find("Doc_0/Document.xml");
  REQUIRE(entry != nullptr);
  CHECK(throws<ofd::ZipError>([&] { (void)archive.extract(*entry); }));
}

TEST(zip_rejects_bomb_over_limit) {
  // Deflate can expand far beyond the payload, so the declared size alone is
  // enough to identify a bomb: the reader must refuse it before allocating.
  constexpr std::uint32_t kDeclaredSize = 600u * 1024u * 1024u;
  REQUIRE(kDeclaredSize > ofd::kInflateMaxOutput);

  const std::vector<std::byte> zip = make_single_entry_zip(
      "Doc_0/bomb.xml", as_bytes(kDeflatedHello), 8, ofd::crc32(as_bytes(kHello)), kDeclaredSize);
  CHECK(throws<ofd::ZipError>([&] { (void)ofd::ZipArchive::open(zip); }));
}

TEST(zip_rejects_name_with_parent_dir) {
  ofd::test::ZipWriter writer;
  writer.add("../x.xml", "x");
  const std::vector<std::byte> zip = writer.finish();
  CHECK(throws<ofd::ZipError>([&] { (void)ofd::ZipArchive::open(zip); }));

  // A parent component hidden in the middle of the path must be refused too.
  ofd::test::ZipWriter nested;
  nested.add("Doc_0/../../x.xml", "x");
  const std::vector<std::byte> nested_zip = nested.finish();
  CHECK(throws<ofd::ZipError>([&] { (void)ofd::ZipArchive::open(nested_zip); }));
}

TEST(zip_rejects_zip64_marker) {
  ofd::test::ZipWriter writer;
  writer.add("OFD.xml", "<ofd:OFD/>");
  std::vector<std::byte> zip = writer.finish();

  // 0xFFFF entry counts in the end-of-central-directory record mark a ZIP64
  // archive, whose real counts live in an extra record this reader ignores.
  const std::size_t eocd = find_eocd(zip);
  patch_u16(zip, eocd + 8, 0xFFFF);
  patch_u16(zip, eocd + 10, 0xFFFF);
  CHECK(throws<ofd::ZipError>([&] { (void)ofd::ZipArchive::open(zip); }));
}

TEST(zip_find_is_case_insensitive) {
  ofd::test::ZipWriter writer;
  writer.add("DOC_0/Document.xml", "body");
  const std::vector<std::byte> zip = writer.finish();
  const ofd::ZipArchive archive = ofd::ZipArchive::open(zip);

  REQUIRE(archive.find("Doc_0/Document.xml") != nullptr);
  REQUIRE(archive.find("doc_0/document.xml") != nullptr);
  CHECK_EQ(as_string(archive.extract(*archive.find("doc_0/DOCUMENT.xml"))), std::string("body"));
  CHECK(archive.find("Doc_0/Other.xml") == nullptr);
}
