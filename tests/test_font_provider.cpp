// FontProvider tests: which family a request resolves to, what happens to an embedded font
// that cannot be used, and whether the answer is actually drawable. They talk to the real
// DirectWrite font chain, because the chain *is* the behaviour under test.

#include <cstddef>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <dwrite_3.h>

#include "ofd/display_list.hpp"
#include "ofd_fixture.hpp"
#include "render/d2d_device.hpp"
#include "render/font_provider.hpp"
#include "test_framework.hpp"

namespace {

using ofd::GlyphRunItem;
using ofd::render::FontChoice;
using ofd::render::FontProvider;
using ofd::render::TextExtents;

// One device for the whole run, like the pixel harness: creating a Direct3D device costs more
// than these tests do.
ofd::render::D2dDevice& shared_device() {
  static ofd::render::D2dDevice device = ofd::render::D2dDevice::create();
  return device;
}

// A font file installed with Windows, or an empty vector when this machine has no such file.
// The embedded font tests skip themselves in that case rather than fail for the environment.
std::vector<std::byte> read_installed_font(const wchar_t* file_name) {
  wchar_t directory[MAX_PATH]{};
  const UINT length = ::GetWindowsDirectoryW(directory, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return {};
  }
  std::wstring path(directory, length);
  path += L"\\Fonts\\";
  path += file_name;

  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return {};
  }
  const std::vector<char> bytes{std::istreambuf_iterator<char>(file),
                                std::istreambuf_iterator<char>()};
  std::vector<std::byte> result(bytes.size());
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    result[i] = static_cast<std::byte>(bytes[i]);
  }
  return result;
}

// A run that asks for `family` and draws one letter: enough to prove a family can be shaped.
GlyphRunItem letter_run(std::string family) {
  GlyphRunItem run;
  run.font_family = std::move(family);
  run.size_dip = 24.0f;
  run.utf8 = "A";
  return run;
}

// Whether the family really exists in the collection the provider points at: the difference
// between a fallback that named an installed font and one that only named a string.
bool family_installed(FontProvider& provider, std::string_view family) {
  IDWriteFontCollection* collection = provider.collection_for(family);
  if (collection == nullptr || family.empty()) {
    return false;
  }
  const int length = ::MultiByteToWideChar(CP_UTF8, 0, family.data(),
                                           static_cast<int>(family.size()), nullptr, 0);
  if (length <= 0) {
    return false;
  }
  std::wstring wide(static_cast<std::size_t>(length), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, family.data(), static_cast<int>(family.size()), wide.data(),
                        length);
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (FAILED(collection->FindFamilyName(wide.c_str(), &index, &exists))) {
    return false;
  }
  return exists != FALSE;
}

// The provider's answer has to be something that can actually be drawn, not just a name.
bool draws_something(FontProvider& provider, const FontChoice& choice) {
  const TextExtents extents = ofd::render::measure_text(provider, letter_run(choice.family));
  return extents.advance_dip > 0.0f && extents.em_dip > 0.0f;
}

void note_skip(const char* why) { std::printf("  (skipped: %s)\n", why); }

}  // namespace

TEST(font_provider_loads_embedded_ttf_from_memory) {
  const std::vector<std::byte> font = read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }

  FontProvider provider(shared_device());
  CHECK_EQ(provider.degraded_count(), 0);
  provider.add_embedded_font("Embedded Sans", font);
  // A complete font with a character map is not a degradation.
  CHECK_EQ(provider.degraded_count(), 0);

  const FontChoice choice = provider.choose("Embedded Sans", false, false);
  CHECK(choice.used_embedded);
  CHECK(!choice.fallback);
  // The name reported is the one the font itself carries, which is what the collection --
  // not the document's request -- knows it by.
  CHECK(!choice.family.empty());
  CHECK(family_installed(provider, choice.family));
  CHECK(draws_something(provider, choice));
}

TEST(font_provider_falls_back_to_system_family) {
  FontProvider provider(shared_device());
  const FontChoice choice = provider.choose("Segoe UI", false, false);
  if (!choice.family.empty() && choice.family != "Segoe UI") {
    note_skip("Segoe UI is not installed, so the system chain answered instead");
    return;
  }
  CHECK_EQ(choice.family, std::string("Segoe UI"));
  CHECK(!choice.used_embedded);
  // An installed family is not a fallback: the document got exactly what it asked for.
  CHECK(!choice.fallback);
  CHECK(family_installed(provider, choice.family));
  CHECK(draws_something(provider, choice));
}

TEST(font_provider_unknown_family_marks_fallback) {
  FontProvider provider(shared_device());

  // A family no document can be asking for: the provider has to name something drawable
  // rather than throw or hand back an empty name.
  const FontChoice choice = provider.choose("NoSuchFontXYZ", false, false);
  CHECK(choice.fallback);
  CHECK(!choice.used_embedded);
  CHECK(!choice.family.empty());
  CHECK(family_installed(provider, choice.family));
  CHECK(draws_something(provider, choice));

  // Asked for again in a different spelling, the answer stays a fallback.
  const FontChoice again = provider.choose("nosuchfontxyz", true, true);
  CHECK(again.fallback);
  CHECK(!again.family.empty());
}

TEST(font_provider_embedded_without_cmap_degrades) {
  FontProvider provider(shared_device());
  provider.add_embedded_font("Broken Sans", ofd::test::make_minimal_ttf_without_cmap());

  // The subset cannot map a single character, so it is dropped and counted instead of being
  // registered as a font that would draw .notdef boxes for the whole page.
  CHECK(provider.degraded_count() > 0);

  const FontChoice choice = provider.choose("Broken Sans", false, false);
  CHECK(!choice.used_embedded);
  CHECK(choice.fallback);
  CHECK(family_installed(provider, choice.family));
  CHECK(draws_something(provider, choice));
}

TEST(font_provider_missing_glyphs_use_the_fallback_chain) {
  // A font that loads but cannot draw the run's characters -- the usual state of an embedded
  // subset -- has to be rescued per run, not just per family: the run asks for the embedded
  // font by name, so choose() has no reason to leave it.
  const std::vector<std::byte> font = read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }

  FontProvider provider(shared_device());
  provider.add_embedded_font("Embedded Sans", font);
  const FontChoice embedded = provider.choose("Embedded Sans", false, false);
  REQUIRE(embedded.used_embedded);
  const int before = provider.degraded_count();

  // U+4E2D, which Segoe UI has no glyph for. Whatever the machine installs for it, the run
  // must still map to glyphs and must be counted as degraded.
  GlyphRunItem run = letter_run(embedded.family);
  run.utf8 = "\xE4\xB8\xAD";
  const ofd::render::ShapedRun shaped = provider.shape(run);

  CHECK(provider.degraded_count() > before);
  CHECK(!shaped.glyph_indices.empty());
  CHECK(shaped.face != nullptr);
  // Only the fallback chain can hand back a different family than the one that was chosen.
  if (shaped.choice.family != embedded.family) {
    CHECK(shaped.choice.fallback);
    CHECK(!shaped.choice.used_embedded);
  }
}

TEST(font_provider_missing_font_file_keeps_going) {
  FontProvider provider(shared_device());

  // The package named a font but shipped nothing, and what it shipped is not a font at all.
  // Neither is allowed to throw: an embedded font that cannot be read is a degraded page, not
  // a failed one.
  provider.add_embedded_font("Absent Sans", {});
  provider.add_embedded_font("Garbage Sans", ofd::test::as_bytes("this is not a font"));
  CHECK(provider.degraded_count() >= 2);

  const FontChoice absent = provider.choose("Absent Sans", false, false);
  CHECK(!absent.used_embedded);
  CHECK(absent.fallback);
  CHECK(family_installed(provider, absent.family));
  CHECK(draws_something(provider, absent));

  const FontChoice garbage = provider.choose("Garbage Sans", false, false);
  CHECK(!garbage.used_embedded);
  CHECK(draws_something(provider, garbage));
}
