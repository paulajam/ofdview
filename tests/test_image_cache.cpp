// Tests for the decoded-image cache: what it decodes, what it keeps, and what it refuses.
// Every fixture is a real PNG or JPEG written by the WIC encoder in ofd_fixture.cpp, so a
// test fails when the decoder stops understanding the files a document actually ships.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "ofd_fixture.hpp"
#include "render/d2d_device.hpp"
#include "render/image_cache.hpp"
#include "test_framework.hpp"

namespace {

using ofd::render::D2dDevice;
using ofd::render::ImageCache;
using ofd::test::encode_jpeg_red_8x8;
using ofd::test::encode_png_red_4x4;

// One device for the whole run: everything in this file draws with it, and creating it
// costs more than every decode here put together.
D2dDevice& shared_device() {
  static D2dDevice device = D2dDevice::create();
  return device;
}

// What one 32bpp bitmap of the given size costs; the cache accounts in these bytes.
constexpr std::size_t png_bytes = 4u * 4u * 4u;
constexpr std::size_t jpeg_bytes = 8u * 8u * 4u;

}  // namespace

TEST_REQUIRES_BACKEND(Direct2D, image_cache_decodes_png) {
  ImageCache cache(shared_device());
  const std::vector<std::byte> png = encode_png_red_4x4();

  ID2D1Bitmap* const bitmap = cache.get("img-1", png);
  REQUIRE(bitmap != nullptr);
  const D2D1_SIZE_U size = bitmap->GetPixelSize();
  CHECK_EQ(size.width, 4u);
  CHECK_EQ(size.height, 4u);

  // The cache reports what it holds, so a caller can see the budget being spent.
  CHECK_EQ(cache.used_bytes(), png_bytes);
}

TEST_REQUIRES_BACKEND(Direct2D, image_cache_decodes_jpeg) {
  ImageCache cache(shared_device());
  const std::vector<std::byte> jpeg = encode_jpeg_red_8x8();

  ID2D1Bitmap* const bitmap = cache.get("img-1", jpeg);
  REQUIRE(bitmap != nullptr);
  const D2D1_SIZE_U size = bitmap->GetPixelSize();
  CHECK_EQ(size.width, 8u);
  CHECK_EQ(size.height, 8u);
  CHECK_EQ(cache.used_bytes(), jpeg_bytes);
}

TEST_REQUIRES_BACKEND(Direct2D, image_cache_hits_do_not_redecode) {
  ImageCache cache(shared_device());
  const std::vector<std::byte> png = encode_png_red_4x4();

  ID2D1Bitmap* const first = cache.get("img-1", png);
  REQUIRE(first != nullptr);
  const std::size_t after_first = cache.used_bytes();

  // The same resource again is the same bitmap: no new allocation and no new bytes. The
  // encoded file is not even looked at, so an empty span still hits.
  ID2D1Bitmap* const second = cache.get("img-1", std::span<const std::byte>{});
  CHECK(second == first);
  CHECK_EQ(cache.used_bytes(), after_first);

  // A different resource is a different entry.
  const std::vector<std::byte> jpeg = encode_jpeg_red_8x8();
  REQUIRE(cache.get("img-2", jpeg) != nullptr);
  CHECK_EQ(cache.used_bytes(), after_first + jpeg_bytes);
}

TEST_REQUIRES_BACKEND(Direct2D, image_cache_evicts_over_budget) {
  // The cap is soft: the entry a caller is about to draw is never the one thrown away, so a
  // budget smaller than one image still draws that image, and only the older entries go.
  ImageCache cache(shared_device(), 1);
  const std::vector<std::byte> png = encode_png_red_4x4();
  REQUIRE(cache.get("img-1", png) != nullptr);
  CHECK_EQ(cache.used_bytes(), png_bytes);

  const std::vector<std::byte> jpeg = encode_jpeg_red_8x8();
  ID2D1Bitmap* const second = cache.get("img-2", jpeg);
  REQUIRE(second != nullptr);

  // The 4 x 4 entry has been evicted, so the account holds the 8 x 8 one alone.
  CHECK_EQ(static_cast<int>(second->GetPixelSize().width), 8);
  CHECK_EQ(cache.used_bytes(), jpeg_bytes);

  // The evicted resource decodes again on the next ask, and evicts the newer one in turn.
  REQUIRE(cache.get("img-1", png) != nullptr);
  CHECK_EQ(cache.used_bytes(), png_bytes);
}

TEST_REQUIRES_BACKEND(Direct2D, image_cache_invalid_bytes_returns_null) {
  ImageCache cache(shared_device());

  // Bytes that are not an image at all are a miss, not a throw: a page whose image file is
  // damaged still draws everything else.
  const std::vector<std::byte> junk(64, std::byte{0x7F});
  CHECK(cache.get("bad", junk) == nullptr);
  CHECK_EQ(cache.used_bytes(), std::size_t{0});

  // Empty bytes are what a resource the package does not ship leaves behind: nothing to
  // decode, and nothing to remember.
  CHECK(cache.get("missing", std::span<const std::byte>{}) == nullptr);
  CHECK_EQ(cache.used_bytes(), std::size_t{0});
}
