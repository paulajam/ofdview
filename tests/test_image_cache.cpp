// Tests for the decoded-image cache: what it decodes, what it keeps, and what it refuses.
// Every fixture is a real PNG or JPEG written by the WIC encoder in ofd_fixture.cpp, so a
// test fails when the decoder stops understanding the files a document actually ships.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "ofd_fixture.hpp"
#include "pixel.hpp"
#include "render/d2d_factory.hpp"
#include "render/image_cache.hpp"
#include "test_framework.hpp"

namespace {

using ofd::render::D2dFactory;
using ofd::render::ImageCache;
using ofd::test::encode_jpeg_red_8x8;
using ofd::test::encode_png_red_4x4;

// One factory for the whole run: its WIC factory does every decode here, and creating it costs
// more than the pictures do.
D2dFactory& shared_factory() {
  static D2dFactory factory = D2dFactory::create();
  return factory;
}

// One target for the whole run. The cache hands bitmaps out for the target it was told about, so
// these tests are about decoding and keeping, not about surfaces.
ofd::test::WicTarget& shared_target() {
  static ofd::test::WicTarget target = ofd::test::make_wic_target(shared_factory(), 64, 64);
  return target;
}

// A cache pointed at the shared target, which is what every case but the target-switching one
// wants.
ImageCache make_cache(std::size_t budget_bytes = 64u * 1024u * 1024u) {
  ImageCache cache(shared_factory(), budget_bytes);
  cache.set_target(shared_target().get());
  return cache;
}

// What one 32bpp bitmap of the given size costs; the cache accounts in these bytes.
constexpr std::size_t png_bytes = 4u * 4u * 4u;
constexpr std::size_t jpeg_bytes = 8u * 8u * 4u;

}  // namespace

// A Direct2D bitmap belongs to the render target that made it, so a cache asked for a picture on
// one target and then another makes a second bitmap. What a caller needs is that the bitmap it is
// handed draws on the target it just named -- whatever the old one pointed at, and even if the
// allocator hands the same address back.
namespace {

HRESULT draw_bitmap_on(ID2D1RenderTarget* target, ID2D1Bitmap* bitmap) {
  target->BeginDraw();
  target->DrawBitmap(bitmap, D2D1::RectF(0.0f, 0.0f, 8.0f, 8.0f));
  return target->EndDraw();
}

}  // namespace

TEST_REQUIRES_BACKEND(Direct2D, image_cache_switches_target) {
  ImageCache cache(shared_factory());
  const std::vector<std::byte> png = encode_png_red_4x4();

  // A bitmap is only valid until the cache next changes target, so each one is drawn with
  // before the cache is moved on -- and the first one is kept alive, so that "a different bitmap
  // came back" is an assertion about the cache rather than about where the allocator put it.
  ofd::test::WicTarget first_target = ofd::test::make_wic_target(shared_factory(), 64, 64);
  cache.set_target(first_target.get());
  ID2D1Bitmap* const first = cache.get("img-1", png);
  REQUIRE(first != nullptr);
  CHECK(SUCCEEDED(draw_bitmap_on(first_target.get(), first)));
  Microsoft::WRL::ComPtr<ID2D1Bitmap> first_held = first;

  ofd::test::WicTarget second_target = ofd::test::make_wic_target(shared_factory(), 64, 64);
  cache.set_target(second_target.get());
  // The encoded bytes are not looked at: only the Direct2D bitmap is made again.
  ID2D1Bitmap* const second = cache.get("img-1", std::span<const std::byte>{});
  REQUIRE(second != nullptr);
  CHECK(second != first_held.Get());
  CHECK(SUCCEEDED(draw_bitmap_on(second_target.get(), second)));

  // Back to the first target: a bitmap is made again for it, not one kept from before, and it
  // draws there. That is what a reused address cannot fake while the old object is still alive.
  cache.set_target(first_target.get());
  ID2D1Bitmap* const third = cache.get("img-1", std::span<const std::byte>{});
  REQUIRE(third != nullptr);
  CHECK(third != first_held.Get());
  CHECK(SUCCEEDED(draw_bitmap_on(first_target.get(), third)));

  // A cache with no target has no surface to hand a bitmap to.
  cache.set_target(nullptr);
  CHECK(cache.get("img-1", std::span<const std::byte>{}) == nullptr);
}

TEST_REQUIRES_BACKEND(Direct2D, image_cache_decodes_png) {
  ImageCache cache = make_cache();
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
  ImageCache cache = make_cache();
  const std::vector<std::byte> jpeg = encode_jpeg_red_8x8();

  ID2D1Bitmap* const bitmap = cache.get("img-1", jpeg);
  REQUIRE(bitmap != nullptr);
  const D2D1_SIZE_U size = bitmap->GetPixelSize();
  CHECK_EQ(size.width, 8u);
  CHECK_EQ(size.height, 8u);
  CHECK_EQ(cache.used_bytes(), jpeg_bytes);
}

TEST_REQUIRES_BACKEND(Direct2D, image_cache_hits_do_not_redecode) {
  ImageCache cache = make_cache();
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
  ImageCache cache = make_cache(1);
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
  ImageCache cache = make_cache();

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
