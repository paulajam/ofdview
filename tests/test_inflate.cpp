#include "ofd_fixture.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/inflate.hpp"
#include "test_framework.hpp"

// Every compressed vector below is genuine zlib output, so a passing test also
// proves the wrapper picked the right framing (raw vs zlib) and parameters.

using ofd::test::as_bytes;

namespace {

// 46-byte bare DEFLATE stream holding the dynamic-Huffman sample page area.
constexpr std::uint8_t kDynamicSample[]{
    0xb3, 0xc9, 0x4f, 0x4b, 0xb1, 0x0a, 0x48, 0x4c, 0x4f, 0x75, 0x2c, 0x4a, 0x4d, 0xb4, 0xb3, 0x09,
    0xc8, 0xa8, 0x2c, 0xce, 0x4c, 0x4e, 0xcc, 0x71, 0xca, 0xaf, 0xb0, 0x33, 0x50, 0x30, 0x50, 0x30,
    0x32, 0x04, 0x62, 0x4b, 0x73, 0x1b, 0x7d, 0x64, 0x09, 0x1b, 0x7d, 0x14, 0x4d, 0x00};

// 13-byte zlib stream (header + Adler-32) holding "hello".
constexpr std::uint8_t kZlibHello[]{
    0x78, 0x9c, 0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x07, 0x00, 0x06, 0x2c, 0x02, 0x15};

// 9-byte bare DEFLATE stored block holding "abcd".
constexpr std::uint8_t kStoredAbcd[]{0x01, 0x04, 0x00, 0xfb, 0xff, 'a', 'b', 'c', 'd'};

std::string as_string(const std::vector<std::byte>& bytes) {
  if (bytes.empty()) {
    return {};
  }
  return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

template <typename Fn>
bool throws_inflate_error(Fn&& fn) {
  try {
    fn();
  } catch (const ofd::InflateError&) {
    return true;
  } catch (...) {
    return false;
  }
  return false;
}

std::vector<std::byte> copy_bytes(std::span<const std::byte> bytes) {
  return {bytes.begin(), bytes.end()};
}

}  // namespace

TEST(inflate_stored_block) {
  const std::uint8_t in[]{0x01, 0x03, 0x00, 0xfc, 0xff, 'O', 'F', 'D'};
  auto out = ofd::inflate_raw(as_bytes(in));
  CHECK_EQ(as_string(out), std::string("OFD"));
}

TEST(inflate_fixed_huffman) {
  const std::uint8_t in[]{0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x01};
  auto out = ofd::inflate_raw(as_bytes(in));
  CHECK_EQ(as_string(out), std::string("hello hello hello hello"));
}

TEST(inflate_dynamic_huffman) {
  auto out = ofd::inflate_raw(as_bytes(kDynamicSample));
  CHECK_EQ(as_string(out),
           std::string("<ofd:PageArea><PhysicalBox>0 0 210 297</PhysicalBox></ofd:PageArea>"));
}

TEST(inflate_zlib_wrapper_checks_adler) {
  CHECK_EQ(as_string(ofd::inflate_zlib(as_bytes(kZlibHello))), std::string("hello"));

  // Flipping the last byte corrupts the Adler-32 trailer, which zlib must verify.
  std::vector<std::byte> corrupted = copy_bytes(as_bytes(kZlibHello));
  corrupted.back() = std::byte{0x16};
  CHECK(throws_inflate_error([&] { (void)ofd::inflate_zlib(std::span<const std::byte>(corrupted)); }));
}

TEST(inflate_truncated_throws) {
  const std::span<const std::byte> stream = as_bytes(kZlibHello);
  std::vector<std::byte> truncated(stream.begin(), stream.end() - 3);
  CHECK(throws_inflate_error([&] { (void)ofd::inflate_zlib(std::span<const std::byte>(truncated)); }));
}

TEST(inflate_trailing_garbage_throws) {
  const std::uint8_t in[]{0x01, 0x03, 0x00, 0xfc, 0xff, 'O', 'F', 'D'};
  std::vector<std::byte> garbage = copy_bytes(as_bytes(in));
  garbage.push_back(std::byte{0x00});
  CHECK(throws_inflate_error([&] { (void)ofd::inflate_raw(std::span<const std::byte>(garbage)); }));
}

TEST(inflate_expected_size_mismatch_throws) {
  CHECK(throws_inflate_error([&] { (void)ofd::inflate_raw(as_bytes(kStoredAbcd), 5); }));
  // An exact expectation still has to be accepted.
  CHECK_EQ(as_string(ofd::inflate_raw(as_bytes(kStoredAbcd), 4)), std::string("abcd"));
}

TEST(inflate_rejects_output_over_limit) {
  CHECK(throws_inflate_error([&] { (void)ofd::inflate_raw(as_bytes(kStoredAbcd), 0, 2); }));
  // Output exactly as large as the limit is not an overrun.
  CHECK_EQ(as_string(ofd::inflate_raw(as_bytes(kStoredAbcd), 0, 4)), std::string("abcd"));
}

TEST(crc32_matches_reference) {
  CHECK_EQ(ofd::crc32(std::span<const std::byte>()), 0u);
  constexpr std::string_view kCheck = "123456789";
  CHECK_EQ(ofd::crc32(as_bytes(kCheck)), 0xCBF43926u);
}
