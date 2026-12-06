// FontProvider tests: which family a request resolves to, what happens to an embedded font
// that cannot be used, and whether the answer is actually drawable. They talk to the real
// DirectWrite font chain, because the chain *is* the behaviour under test.

#include <cmath>
#include <cstddef>
#include <limits>
#include <cstdio>
#include <string>
#include <vector>

#include <dwrite_3.h>

#include "ofd/display_list.hpp"
#include "ofd_fixture.hpp"
#include "render/font_provider.hpp"
#include "render/font_style.hpp"
#include "test_framework.hpp"

namespace {

using ofd::GlyphRunItem;
using ofd::render::FontChoice;
using ofd::render::FontProvider;
using ofd::render::TextExtents;

// The stretch a run opens with. A run the document's own face can draw whole has exactly one;
// these tests are about that case, and about what happens when it cannot.
const ofd::render::ShapedSegment* first_segment(const ofd::render::ShapedRun& shaped) {
  return shaped.segments.empty() ? nullptr : &shaped.segments.front();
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

TEST_REQUIRES_BACKEND(Direct2D, font_provider_keeps_both_characters_advance_on_a_ligature) {
  // 11.4.3: two characters drawn as one glyph. The ligature carries the advance of both, so the
  // rest of the line starts where the two characters ended and not where the one glyph does.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }
  FontProvider provider;
  provider.add_embedded_font("Ligature Sans", font, 0);

  GlyphRunItem probe = letter_run("Ligature Sans");
  probe.embedded_font = 0;
  probe.utf8 = "AB";
  const ofd::render::ShapedRun mapped = provider.shape(probe);
  REQUIRE(!mapped.segments.empty());
  REQUIRE(mapped.segments.front().glyph_indices.size() == std::size_t{2});

  GlyphRunItem ligature = probe;
  ligature.glyph_ids = {mapped.segments.front().glyph_indices[0]};
  ligature.glyph_at = {0};
  ligature.advances_dip = {10.0f, 5.0f};
  const ofd::render::ShapedRun shaped = provider.shape(ligature);
  const ofd::render::ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->glyph_indices.size() == std::size_t{1});
  CHECK_EQ(segment->glyph_indices[0], mapped.segments.front().glyph_indices[0]);
  REQUIRE(segment->glyph_advances.size() == std::size_t{1});
  CHECK_EQ(segment->glyph_advances[0], 15.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_draws_one_character_as_its_two_glyphs) {
  // 11.4.4: one character, two glyphs. The first carries the character's advance and the second
  // none, so the pair occupies one character's width and the next character follows it.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }
  FontProvider provider;
  provider.add_embedded_font("Mark Sans", font, 0);

  GlyphRunItem probe = letter_run("Mark Sans");
  probe.embedded_font = 0;
  probe.utf8 = "A";
  const ofd::render::ShapedRun mapped = provider.shape(probe);
  REQUIRE(!mapped.segments.empty());
  REQUIRE(!mapped.segments.front().glyph_indices.empty());
  const UINT16 glyph = mapped.segments.front().glyph_indices.front();

  GlyphRunItem composed = probe;
  composed.glyph_ids = {glyph, glyph};
  composed.glyph_at = {0, 0};
  composed.advances_dip = {12.0f};
  const ofd::render::ShapedRun shaped = provider.shape(composed);
  const ofd::render::ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->glyph_indices.size() == std::size_t{2});
  REQUIRE(segment->glyph_advances.size() == std::size_t{2});
  CHECK_EQ(segment->glyph_advances[0], 12.0f);
  CHECK_EQ(segment->glyph_advances[1], 0.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_slants_a_family_that_has_no_italic_face) {
  // `Italic` (表 45) asks for a slanted face. A family that only ships the upright one -- an
  // embedded subset, here -- gets DirectWrite's simulated oblique, so the run is still slanted and
  // the page reads the way the document asked; GDI+ synthesises the same slant of its own.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }
  FontProvider provider;
  provider.add_embedded_font("Upright Only", font, 0);

  GlyphRunItem upright = letter_run("Upright Only");
  upright.embedded_font = 0;
  const ofd::render::ShapedRun upright_run = provider.shape(upright);
  REQUIRE(first_segment(upright_run) != nullptr);
  CHECK_EQ(upright_run.segments.front().face->GetSimulations(), DWRITE_FONT_SIMULATIONS_NONE);

  GlyphRunItem slanted = upright;
  slanted.italic = true;
  const ofd::render::ShapedRun slanted_run = provider.shape(slanted);
  REQUIRE(first_segment(slanted_run) != nullptr);
  CHECK((slanted_run.segments.front().face->GetSimulations() &
         DWRITE_FONT_SIMULATIONS_OBLIQUE) != 0);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_picks_the_face_a_weight_asks_for) {
  // 表 45's `Weight` runs 100..900, and 300 is not 400: the family's own Light face is what a
  // document that asked for one has to get, not the regular face rounded to.
  FontProvider provider;
  FontChoice choice = provider.choose("Segoe UI", false, false);
  if (choice.family != "Segoe UI") {
    note_skip("Segoe UI is not installed");
    return;
  }

  GlyphRunItem light = letter_run("Segoe UI");
  light.weight = 300;
  const ofd::render::ShapedRun shaped_light = provider.shape(light);
  const ofd::render::ShapedSegment* const light_segment = first_segment(shaped_light);
  REQUIRE(light_segment != nullptr);
  Microsoft::WRL::ComPtr<IDWriteFontFace3> light_face;
  REQUIRE(SUCCEEDED(light_segment->face.As(&light_face)));
  CHECK_EQ(static_cast<int>(light_face->GetWeight()), 300);

  GlyphRunItem black = letter_run("Segoe UI");
  black.weight = 900;
  const ofd::render::ShapedRun shaped_black = provider.shape(black);
  const ofd::render::ShapedSegment* const black_segment = first_segment(shaped_black);
  REQUIRE(black_segment != nullptr);
  Microsoft::WRL::ComPtr<IDWriteFontFace3> black_face;
  REQUIRE(SUCCEEDED(black_segment->face.As(&black_face)));
  CHECK_EQ(static_cast<int>(black_face->GetWeight()), 900);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_stands_in_a_face_of_the_shape_a_font_declares) {
  // 表 44 gives a font resource `Serif` and `FixedWidth` "用于匹配替代字型": a family that is not
  // installed is stood in for by a face of the same shape, so a fixed-width amount column keeps
  // lining up and a serifed title keeps its serifs.
  FontProvider provider;
  const FontChoice fixed = provider.choose("NoSuchFontXYZ", false, false, /*allow_embedded=*/true,
                                           /*fixed_width=*/true, /*serif=*/false);
  CHECK(fixed.fallback);
  CHECK(fixed.family == "Consolas" || fixed.family == "Courier New" ||
        fixed.family == "Lucida Console");

  const FontChoice serifed = provider.choose("NoSuchFontXYZ", false, false,
                                             /*allow_embedded=*/true, /*fixed_width=*/false,
                                             /*serif=*/true);
  CHECK(serifed.fallback);
  CHECK(serifed.family == "Times New Roman" || serifed.family == "Georgia" ||
        serifed.family == "Cambria");

  // A resource that declares neither is left to the chain, which answers with neither shape.
  const FontChoice plain =
      provider.choose("NoSuchFontXYZ", false, false, /*allow_embedded=*/true);
  CHECK(plain.fallback);
  CHECK(plain.family != "Consolas");
  CHECK(plain.family != "Times New Roman");
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_loads_embedded_ttf_from_memory) {
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }

  FontProvider provider;
  CHECK_EQ(provider.degraded_count(), 0);
  provider.add_embedded_font("Embedded Sans", font, 0);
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

TEST_REQUIRES_BACKEND(Direct2D, font_provider_falls_back_to_system_family) {
  FontProvider provider;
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

TEST_REQUIRES_BACKEND(Direct2D, font_provider_unknown_family_marks_fallback) {
  FontProvider provider;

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

TEST_REQUIRES_BACKEND(Direct2D, font_provider_embedded_without_cmap_answers_only_glyphs) {
  FontProvider provider;
  provider.add_embedded_font("Broken Sans", ofd::test::make_minimal_ttf_without_cmap(), 0);

  // A subset that lost its `cmap` can draw by glyph index and by nothing else. A by-name lookup
  // must never answer with it -- every character would come out as a box -- so the system face
  // answers a run that has to map its characters.
  const FontChoice choice = provider.choose("Broken Sans", false, false);
  CHECK(!choice.used_embedded);
  CHECK(choice.fallback);
  CHECK(family_installed(provider, choice.family));
  CHECK(draws_something(provider, choice));

  GlyphRunItem run = letter_run("Broken Sans");
  run.embedded_font = 0;
  const ofd::render::ShapedRun shaped = provider.shape(run);
  REQUIRE(!shaped.segments.empty());
  // The file's own map would answer glyph 0 for every character; the system face answers with
  // the glyph 'A' really has, which is the difference between the run and a box.
  CHECK(!shaped.segments.front().glyph_indices.empty());
  CHECK(shaped.segments.front().glyph_indices.front() != 0);
  CHECK(provider.degraded_count() > 0);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_draws_a_nameless_subset_by_glyph_index) {
  // The hardest case a protected document hands over: a subset stripped of its `cmap` and of its
  // `name`, so no character map can map it and no family lookup can find it. Only the glyph indices
  // the document wrote are left, and they address the file itself -- which is why the file's own
  // face has to answer them, not a system family that was never named.
  FontProvider provider;
  provider.add_embedded_font("Broken Sans", ofd::test::make_minimal_ttf_without_name(), 0);

  GlyphRunItem run = letter_run("Broken Sans");
  run.embedded_font = 0;
  run.glyph_ids = {0};
  run.advances_dip = {24.0f};
  run.advances_are_absolute = true;
  const ofd::render::ShapedRun shaped = provider.shape(run);
  REQUIRE(!shaped.segments.empty());
  // The stretch is the document's own file, and the glyph is the index it wrote.
  CHECK_EQ(shaped.segments.front().family, std::string("Broken Sans"));
  REQUIRE(shaped.segments.front().glyph_indices.size() == std::size_t{1});
  CHECK_EQ(static_cast<int>(shaped.segments.front().glyph_indices.front()), 0);
  // Drawing as the document wrote it degrades nothing.
  CHECK_EQ(provider.degraded_count(), 0);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_remembers_a_font_it_refused) {
  FontProvider provider;
  std::vector<std::byte> broken;
  for (const char c : std::string("this is not a font at all")) {
    broken.push_back(static_cast<std::byte>(c));
  }

  provider.add_embedded_font("Broken Sans", broken, 0);
  const int after_first = provider.degraded_count();
  CHECK(after_first > 0);

  // The renderer offers a page's fonts again on every draw. A font that cannot be used must not
  // be parsed a second time, and the count is a diagnostic of the document -- not of how often
  // the page was painted -- so it must not grow either.
  provider.add_embedded_font("Broken Sans", broken, 1);
  CHECK_EQ(provider.degraded_count(), after_first);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_missing_glyphs_use_the_fallback_chain) {
  // A font that loads but cannot draw the run's characters -- the usual state of an embedded
  // subset -- has to be rescued per run, not just per family: the run asks for the embedded
  // font by name, so choose() has no reason to leave it.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }

  FontProvider provider;
  provider.add_embedded_font("Embedded Sans", font, 0);
  const FontChoice embedded = provider.choose("Embedded Sans", false, false);
  REQUIRE(embedded.used_embedded);
  const int before = provider.degraded_count();

  // U+4E2D, which Segoe UI has no glyph for. Whatever the machine installs for it, the run
  // must still map to glyphs and must be counted as degraded.
  GlyphRunItem run = letter_run(embedded.family);
  run.embedded_font = 0;
  run.utf8 = "\xE4\xB8\xAD";
  const ofd::render::ShapedRun shaped = provider.shape(run);

  CHECK(provider.degraded_count() > before);
  const ofd::render::ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  CHECK(!segment->glyph_indices.empty());
  CHECK(segment->face != nullptr);
  // Only the fallback chain can hand back a different family than the one that was chosen.
  if (shaped.choice.family != embedded.family) {
    CHECK(shaped.choice.fallback);
    CHECK(!shaped.choice.used_embedded);
  }
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_splits_a_run_the_requested_face_cannot_draw) {
  // "A" is in every Latin face and U+4E2D is in none of them. Shaping the whole run with one face
  // leaves that character as .notdef -- a box on the page -- which is what a document whose
  // embedded subset lost its cmap produces, and what the invoice-free scan of intro-数科 found on
  // page 5. The run comes back in stretches instead, each mapped by a face that has its
  // characters, and the stretches add up to the run.
  FontProvider provider;
  GlyphRunItem run = letter_run("Arial");
  run.size_dip = 24.0f;
  run.utf8 = "A\xE4\xB8\xAD";
  const ofd::render::ShapedRun shaped = provider.shape(run);
  REQUIRE(!shaped.segments.empty());

  std::size_t glyphs = 0;
  float total = 0.0f;
  for (const ofd::render::ShapedSegment& segment : shaped.segments) {
    REQUIRE(segment.face != nullptr);
    REQUIRE(!segment.glyph_indices.empty());
    // The one thing no stretch may contain: the glyph a font draws for a character it lacks.
    for (const UINT16 index : segment.glyph_indices) {
      CHECK(index != 0);
    }
    glyphs += segment.glyph_indices.size();
    total += segment.advance_dip;
  }
  CHECK_EQ(glyphs, std::size_t{2});
  CHECK(shaped.advance_total > 0.0f);
  // Each stretch reports the advance it takes; the renderer draws the next one that far along.
  CHECK(std::abs(shaped.advance_total - total) < 1e-4f);
}

// A document names the face it was written with; the machine usually has none of them. The name
// declares the style, and the style is what the stand-in is chosen by -- otherwise every one of
// them becomes the same sans face.
// The provider holds a DirectWrite factory and nothing else: no render target, no device. That
// is what lets a document's fonts outlive a window surface that had to be rebuilt.
TEST(font_provider_needs_no_graphics_device) {
  ofd::render::FontProvider provider;
  CHECK(!provider.choose("Segoe UI", false, false).family.empty());
}

TEST(font_style_stand_in_reads_the_style_a_name_declares) {
  CHECK_EQ(ofd::render::style_stand_in("\xE6\x96\xB9\xE6\xAD\xA3\xE5\xB0\x8F\xE6\xA0\x87\xE5\xAE\x8B"
                                       "\xE4\xBD\x93"),
           std::string("SimSun"));  // 方正小标宋体
  CHECK_EQ(ofd::render::style_stand_in("\xE9\xBB\x91\xE4\xBD\x93"),
           std::string("Microsoft YaHei"));  // 黑体
  CHECK_EQ(ofd::render::style_stand_in("\xE6\xA5\xB7\xE4\xBD\x93"),
           std::string("KaiTi"));  // 楷体
  CHECK_EQ(ofd::render::style_stand_in("\xE4\xBB\xBF\xE5\xAE\x8B"), std::string("FangSong"));  // 仿宋
  CHECK_EQ(ofd::render::style_stand_in("Arial"), std::string());
  CHECK_EQ(ofd::render::style_stand_in(""), std::string());
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_prefers_the_style_a_missing_name_declares) {
  // "方正小标宋体" is not installed on a stock Windows; the run has to come out in a Song face
  // rather than whichever sans the system chain happens to open with.
  FontProvider provider;
  if (provider.collection_for("SimSun") == nullptr) {
    note_skip("SimSun is not installed");
    return;
  }
  const ofd::render::FontChoice choice = provider.choose(
      "\xE6\x96\xB9\xE6\xAD\xA3\xE5\xB0\x8F\xE6\xA0\x87\xE5\xAE\x8B\xE4\xBD\x93", false, false);
  CHECK_EQ(choice.family, std::string("SimSun"));
  CHECK(choice.fallback);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_missing_font_file_keeps_going) {
  FontProvider provider;

  // The package named a font but shipped nothing, and what it shipped is not a font at all.
  // Neither is allowed to throw: an embedded font that cannot be read is a degraded page, not
  // a failed one.
  provider.add_embedded_font("Absent Sans", {}, 0);
  provider.add_embedded_font("Garbage Sans", ofd::test::as_bytes("this is not a font"), 1);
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

TEST_REQUIRES_BACKEND(Direct2D, font_provider_offsets_y_move_glyphs) {
  // The item's per-character downward offsets become DWRITE_GLYPH_OFFSET ascender offsets,
  // which run the other way: a glyph moved 10 DIP down carries -10.
  FontProvider provider;
  GlyphRunItem run;
  run.font_family = "Segoe UI";
  run.size_dip = 20.0f;
  run.utf8 = "ABC";
  run.offsets_y_dip = {0.0f, 10.0f, 25.0f};

  const ofd::render::ShapedRun shaped = provider.shape(run);
  const ofd::render::ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->face != nullptr);
  REQUIRE(segment->glyph_offsets.size() == segment->glyph_indices.size());
  REQUIRE(segment->glyph_indices.size() == std::size_t{3});
  CHECK_EQ(segment->glyph_offsets[0].ascenderOffset, 0.0f);
  CHECK_EQ(segment->glyph_offsets[1].ascenderOffset, -10.0f);
  CHECK_EQ(segment->glyph_offsets[2].ascenderOffset, -25.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_offsets_y_move_named_glyphs_down) {
  // `DeltaY` and `CGTransform` together: a run drawn by glyph index has to put its glyphs on
  // their rows exactly as one the character map placed does -- a positive DeltaY is a move
  // down the page, so the ascender offset it becomes is the negated value.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }
  FontProvider provider;
  provider.add_embedded_font("Row Sans", font, 0);

  GlyphRunItem probe = letter_run("Row Sans");
  probe.embedded_font = 0;
  probe.utf8 = "ABC";
  const ofd::render::ShapedRun mapped = provider.shape(probe);
  REQUIRE(!mapped.segments.empty());
  REQUIRE(mapped.segments.front().glyph_indices.size() == std::size_t{3});

  GlyphRunItem named = probe;
  named.glyph_ids = mapped.segments.front().glyph_indices;
  named.offsets_y_dip = {0.0f, 10.0f, 25.0f};
  const ofd::render::ShapedRun shaped = provider.shape(named);
  const ofd::render::ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->glyph_offsets.size() == std::size_t{3});
  CHECK_EQ(segment->glyph_offsets[0].ascenderOffset, 0.0f);
  CHECK_EQ(segment->glyph_offsets[1].ascenderOffset, -10.0f);
  CHECK_EQ(segment->glyph_offsets[2].ascenderOffset, -25.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_keeps_a_negative_advance) {
  // OFD clears a password row with a negative advance, so a zero advance may mean "ask the
  // font" but a negative one is a real movement back to the left margin.
  FontProvider provider;
  GlyphRunItem run;
  run.font_family = "Segoe UI";
  run.size_dip = 20.0f;
  run.utf8 = "ABCD";
  run.advances_dip = {10.0f, 10.0f, -15.0f, 10.0f};

  const ofd::render::ShapedRun shaped = provider.shape(run);
  const ofd::render::ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->face != nullptr);
  REQUIRE(segment->glyph_advances.size() == std::size_t{4});
  CHECK_EQ(segment->glyph_advances[0], 10.0f);
  CHECK_EQ(segment->glyph_advances[1], 10.0f);
  CHECK_EQ(segment->glyph_advances[2], -15.0f);
  CHECK_EQ(segment->glyph_advances[3], 10.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_keeps_a_written_zero_advance) {
  // 表 46's DeltaX is the offset the document wrote, so a 0 is a position: the glyph stays where
  // the one before it was drawn. Only an entry that is not a number at all -- the marker the
  // layout layer writes when the document ran out of entries -- asks the face how wide the glyph
  // is.
  FontProvider provider;
  GlyphRunItem run;
  run.font_family = "Segoe UI";
  run.size_dip = 20.0f;
  run.utf8 = "ABCD";
  run.advances_dip = {0.0f, 12.0f, 0.0f, 12.0f};

  const ofd::render::ShapedRun shaped = provider.shape(run);
  const ofd::render::ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->glyph_advances.size() == std::size_t{4});
  CHECK_EQ(segment->glyph_advances[0], 0.0f);
  CHECK_EQ(segment->glyph_advances[1], 12.0f);
  CHECK_EQ(segment->glyph_advances[2], 0.0f);
  CHECK_EQ(segment->glyph_advances[3], 12.0f);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_measures_an_unknown_advance) {
  // The same run with the zeros replaced by the layout layer's "no advance written" marker: now
  // the face supplies those two widths, so the stretch is as wide as it would be unmeasured.
  FontProvider provider;
  GlyphRunItem written;
  written.font_family = "Segoe UI";
  written.size_dip = 20.0f;
  written.utf8 = "ABCD";
  written.advances_dip = {std::numeric_limits<float>::quiet_NaN(), 12.0f,
                          std::numeric_limits<float>::quiet_NaN(), 12.0f};

  const ofd::render::ShapedRun shaped = provider.shape(written);
  const ofd::render::ShapedSegment* const segment = first_segment(shaped);
  REQUIRE(segment != nullptr);
  REQUIRE(segment->glyph_advances.size() == std::size_t{4});
  CHECK(segment->glyph_advances[0] > 0.0f);
  CHECK_EQ(segment->glyph_advances[1], 12.0f);
  CHECK(segment->glyph_advances[2] > 0.0f);
  CHECK(std::isfinite(segment->glyph_advances[3]));
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_uses_the_file_a_run_names_not_its_twin) {
  // A document may ship several subsets of one face -- this deck has three files called
  // "HelveticaNeue", each holding a different slice of the alphabet. A run names one file by its
  // display-list index, and that file's glyphs are the only ones that are right for it: borrowing
  // a same-named sibling draws blanks where the sibling has no outline.
  const std::vector<std::byte> complete = ofd::test::read_installed_font(L"segoeui.ttf");
  if (complete.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }
  FontProvider provider;
  provider.add_embedded_font("Twin Sans", ofd::test::make_minimal_ttf_without_cmap(), 0);
  provider.add_embedded_font("Twin Sans", complete, 1);

  // Index 0 is the subset with no character map: it cannot map the run's characters, so the run
  // written with it goes to the system chain instead of being drawn with index 1's file, which
  // merely shares its name.
  GlyphRunItem refused = letter_run("Twin Sans");
  refused.embedded_font = 0;
  const ofd::render::ShapedRun degraded = provider.shape(refused);
  REQUIRE(!degraded.segments.empty());
  CHECK(degraded.segments.front().family != "Twin Sans");

  // Index 1 is the complete file, and it answers for a run that names it.
  GlyphRunItem exact = letter_run("Twin Sans");
  exact.embedded_font = 1;
  const ofd::render::ShapedRun shaped = provider.shape(exact);
  CHECK(shaped.choice.used_embedded);
  REQUIRE(!shaped.segments.empty());
  CHECK(shaped.segments.front().face != nullptr);
}

TEST_REQUIRES_BACKEND(Direct2D, font_provider_draws_the_glyphs_a_run_names) {
  // A document that hands the glyphs over (`CGTransform`) must be drawn with exactly those glyphs:
  // they are the layouter's own choice and the only thing a subset without a `cmap` can draw.
  const std::vector<std::byte> font = ofd::test::read_installed_font(L"segoeui.ttf");
  if (font.empty()) {
    note_skip("%WINDIR%\\Fonts\\segoeui.ttf is not installed");
    return;
  }
  FontProvider provider;
  provider.add_embedded_font("Index Sans", font, 0);

  // What the face answers for the same text by character, so the indices below are real ones and
  // the advances they bring can be compared.
  GlyphRunItem probe = letter_run("Index Sans");
  probe.embedded_font = 0;
  probe.utf8 = "ABC";
  const ofd::render::ShapedRun mapped = provider.shape(probe);
  REQUIRE(!mapped.segments.empty());
  REQUIRE(mapped.segments.front().glyph_indices.size() == std::size_t{3});
  const std::vector<UINT16> indices = mapped.segments.front().glyph_indices;

  // The same indices, with the advances the document wrote: both are handed through untouched.
  GlyphRunItem named = probe;
  named.glyph_ids = indices;
  named.advances_dip = {10.0f, 20.0f, 30.0f};
  named.advances_are_absolute = true;
  const ofd::render::ShapedRun shaped = provider.shape(named);
  CHECK(shaped.choice.used_embedded);
  REQUIRE(shaped.segments.size() == std::size_t{1});
  CHECK(shaped.segments.front().glyph_indices == indices);
  REQUIRE(shaped.segments.front().glyph_advances.size() == std::size_t{3});
  CHECK_EQ(shaped.segments.front().glyph_advances[0], 10.0f);
  CHECK_EQ(shaped.segments.front().glyph_advances[1], 20.0f);
  CHECK_EQ(shaped.segments.front().glyph_advances[2], 30.0f);

  // No written advance asks the face how wide the glyph is, exactly as the character path does.
  GlyphRunItem measured = probe;
  measured.glyph_ids = indices;
  measured.advances_dip.clear();
  const ofd::render::ShapedRun by_metrics = provider.shape(measured);
  REQUIRE(by_metrics.segments.size() == std::size_t{1});
  REQUIRE(by_metrics.segments.front().glyph_advances.size() == std::size_t{3});
  for (std::size_t index = 0; index < 3; ++index) {
    CHECK_EQ(by_metrics.segments.front().glyph_advances[index],
             mapped.segments.front().glyph_advances[index]);
  }
}
