#include "render/gdiplus/gdiplus_fonts.hpp"

#include "render/font_style.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace ofd::render {
namespace {

// The families tried when the one the document asked for cannot draw the run, in order. A document
// whose font went missing is far more likely to be Chinese than not, so the Chinese faces come first
// and a Latin face last, where something always answers. The chain is fixed rather than discovered:
// GDI+ has no system fallback service to ask, and a list this short is what the check below can walk
// on every run without costing the frame.
constexpr const wchar_t* kFallbackFamilies[] = {L"Microsoft YaHei", L"SimSun", L"Segoe UI"};

// The height a candidate face is selected at when its coverage is checked. Which characters a font
// maps does not depend on the height, and a page's largest size would only make the check dearer.
constexpr int kCheckFontHeight = 12;

// How many (family, text) coverage answers are kept. A repaint of the same page asks the same
// questions; a document with more distinct runs than this re-asks the rest, which is why the cache is
// a repaint accelerator and not a store.
constexpr std::size_t kMaxCoverageEntries = 4096;

// What GetGlyphIndicesW writes for a character the selected font has no glyph for.
constexpr WORD kNoGlyph = 0xFFFF;

bool equals_icase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    unsigned char left = static_cast<unsigned char>(a[i]);
    unsigned char right = static_cast<unsigned char>(b[i]);
    if (left >= 'A' && left <= 'Z') {
      left = static_cast<unsigned char>(left + 32);
    }
    if (right >= 'A' && right <= 'Z') {
      right = static_cast<unsigned char>(right + 32);
    }
    if (left != right) {
      return false;
    }
  }
  return true;
}

// Two family names spelled the same way but for case are one family, and a name written in Chinese is
// compared as written: the ordinal comparison is what a font table's own names are, not a locale's.
bool equals_icase(std::wstring_view a, std::wstring_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  if (a.empty()) {
    return true;
  }
  return ::CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

}  // namespace

RunText decode_run_text(std::string_view utf8) {
  RunText decoded;
  decoded.starts.push_back(0);
  const auto* bytes = reinterpret_cast<const unsigned char*>(utf8.data());
  std::size_t i = 0;
  while (i < utf8.size()) {
    const unsigned char lead = bytes[i];
    std::uint32_t code_point = 0;
    std::size_t extra = 0;
    if (lead < 0x80) {
      code_point = lead;
    } else if ((lead & 0xE0) == 0xC0) {
      code_point = lead & 0x1Fu;
      extra = 1;
    } else if ((lead & 0xF0) == 0xE0) {
      code_point = lead & 0x0Fu;
      extra = 2;
    } else if ((lead & 0xF8) == 0xF0) {
      code_point = lead & 0x07u;
      extra = 3;
    } else {
      // A byte that cannot start a sequence: it stands for one replacement character, so the code
      // points before and after it keep their own places in the advances and offsets.
      decoded.text.push_back(L'\uFFFD');
      decoded.starts.push_back(static_cast<std::uint32_t>(decoded.text.size()));
      ++i;
      continue;
    }
    bool valid = i + extra < utf8.size();
    for (std::size_t k = 1; valid && k <= extra; ++k) {
      if ((bytes[i + k] & 0xC0) != 0x80) {
        valid = false;
      } else {
        code_point = (code_point << 6) | (bytes[i + k] & 0x3Fu);
      }
    }
    if (!valid || code_point > 0x10FFFF) {
      decoded.text.push_back(L'\uFFFD');
      decoded.starts.push_back(static_cast<std::uint32_t>(decoded.text.size()));
      ++i;
      continue;
    }
    i += extra + 1;
    if (code_point >= 0x10000) {
      code_point -= 0x10000;
      decoded.text.push_back(static_cast<wchar_t>(0xD800 + (code_point >> 10)));
      decoded.text.push_back(static_cast<wchar_t>(0xDC00 + (code_point & 0x3FF)));
    } else {
      decoded.text.push_back(static_cast<wchar_t>(code_point));
    }
    decoded.starts.push_back(static_cast<std::uint32_t>(decoded.text.size()));
  }
  return decoded;
}

bool GdiPlusFonts::FaceKey::operator<(const FaceKey& other) const {
  if (family != other.family) {
    return family < other.family;
  }
  if (size != other.size) {
    return size < other.size;
  }
  return style < other.style;
}

GdiPlusFonts::GdiPlusFonts() = default;

GdiPlusFonts::~GdiPlusFonts() {
  reset();
  if (check_dc_ != nullptr) {
    ::DeleteDC(check_dc_);
  }
}

void GdiPlusFonts::add_embedded(std::string_view family, std::span<const std::byte> bytes) {
  if (family.empty() || bytes.empty() || bytes.size() > (std::numeric_limits<INT>::max)()) {
    return;
  }
  // A renderer hands a page's fonts over on every draw, so the same file offered again has to be
  // free: the name and the file size identify it, and neither costs a read of the bytes. Two
  // different files sharing a family name and a size would be taken for one another, which is the
  // price of not re-parsing megabytes per frame.
  for (const std::unique_ptr<EmbeddedFont>& held : embedded_fonts_) {
    if (held->bytes.size() == bytes.size() && equals_icase(held->family, family)) {
      return;
    }
  }

  if (embedded_ == nullptr) {
    embedded_ = std::make_unique<Gdiplus::PrivateFontCollection>();
  }
  const INT before = embedded_->GetFamilyCount();
  auto loaded = std::make_unique<EmbeddedFont>();
  loaded->family = std::string(family);
  loaded->bytes.assign(bytes.begin(), bytes.end());
  if (embedded_->AddMemoryFont(loaded->bytes.data(), static_cast<INT>(loaded->bytes.size())) !=
      Gdiplus::Ok) {
    // A file GDI+ refuses is no registration at all: the family stays unknown, and the resolution
    // chain answers for the run the way it does for any family the document did not ship.
    return;
  }
  const INT after = embedded_->GetFamilyCount();
  // The collection now reads the font out of `loaded->bytes`, so that copy has to stay alive for as
  // long as the collection does -- whatever is learned about the file below. It is therefore recorded
  // before anything can fail, and a file nothing could be learned about simply never answers a
  // lookup.
  EmbeddedFont* const held = loaded.get();
  embedded_fonts_.push_back(std::move(loaded));
  // GDI gets the same pinned bytes as a memory font: the coverage check below selects faces through
  // GDI, and a font only the private collection holds is one GDI answers about with a substitute --
  // whose verdict then lands on the document's face, in both directions. A memory font wins the name
  // even against an installed family of the same name, which is the collision a document's font
  // normally causes. A file GDI will not take (a subset that lost its `cmap`, say) leaves no handle,
  // and the registration is then one the collection holds and resolution never returns: a face GDI
  // cannot measure is not a candidate, so the chain answers for the family and the run is counted
  // degraded -- readable text over the document's own subset, the verdict DirectWrite reaches on that
  // file.
  DWORD gdi_fonts = 0;
  HANDLE const mem_handle = ::AddFontMemResourceEx(
      held->bytes.data(), static_cast<DWORD>(held->bytes.size()), nullptr, &gdi_fonts);
  if (mem_handle != nullptr) {
    if (gdi_fonts > 0) {
      held->mem_handle = mem_handle;
    } else {
      ::RemoveFontMemResourceEx(mem_handle);
    }
  }
  if (after <= before) {
    // The file loaded but added no family -- a collection that already held it, or a file whose
    // names are all broken. There is nothing to look up.
    return;
  }

  // The family the file itself carries, which is the name GDI+ resolves it by. A document names its
  // font with the name the font has in its own table, but nothing stops it from writing another, so
  // both spellings are kept: `family` is what a run asks for, `resolved` is what answers.
  std::vector<Gdiplus::FontFamily> families(static_cast<std::size_t>(after));
  INT found = 0;
  if (embedded_->GetFamilies(after, families.data(), &found) != Gdiplus::Ok || found <= before) {
    return;
  }
  const Gdiplus::FontFamily& added = families[static_cast<std::size_t>(before)];
  WCHAR name[LF_FACESIZE]{};
  if (added.GetFamilyName(name) != Gdiplus::Ok) {
    return;
  }
  held->resolved = name;
  held->em_height = added.GetEmHeight(Gdiplus::FontStyleRegular);
  held->cell_ascent = added.GetCellAscent(Gdiplus::FontStyleRegular);
}

const GdiPlusFonts::EmbeddedFont* GdiPlusFonts::embedded_for(std::string_view family) const {
  if (family.empty()) {
    return nullptr;
  }
  const std::wstring wide = decode_run_text(family).text;
  for (const std::unique_ptr<EmbeddedFont>& held : embedded_fonts_) {
    // The document asks with the name it wrote; the collection knows the font by the name the font
    // itself carries. Either spelling finds it.
    if (equals_icase(held->family, family) || equals_icase(held->resolved, wide)) {
      return held.get();
    }
  }
  return nullptr;
}

const GdiPlusFonts::EmbeddedFont* GdiPlusFonts::registered(std::wstring_view family) const noexcept {
  for (const std::unique_ptr<EmbeddedFont>& held : embedded_fonts_) {
    // The collection may still hold the face -- GDI+ loaded a file GDI would not -- but resolution
    // never returns it: a face no GDI call can measure is one no coverage check can vouch for, so the
    // family is left to the chain and the run is counted degraded, the verdict Direct2D reaches on the
    // same file. The gate is the handle, and it holds for every spelling: neither the name the file
    // carries nor the name the document wrote resolves to a refused registration. An entry that added
    // no family is gated the same way -- its name is empty, and a name that was never learned must not
    // match, because the collection holds no such face and a font asked of it is a substitute.
    if (held->mem_handle != nullptr && !held->resolved.empty() &&
        equals_icase(held->resolved, family)) {
      return held.get();
    }
  }
  return nullptr;
}

Gdiplus::Font* GdiPlusFonts::font_for(std::wstring_view family, float size, int style) {
  const FaceKey key{std::wstring(family), size, style};
  const std::map<FaceKey, Face>::iterator known = faces_.find(key);
  if (known != faces_.end()) {
    return known->second.font.get();
  }

  Face face;
  const std::wstring name(family);
  const EmbeddedFont* const embedded = embedded_ != nullptr ? registered(family) : nullptr;
  if (embedded != nullptr) {
    // A family the embedded collection holds is looked up there first: the document's own font must
    // win over an installed one of the same name, which is the whole point of shipping it. Its metrics
    // are the ones recorded with the file, because the collection's family cannot be asked of the face
    // again.
    face.font = std::make_unique<Gdiplus::Font>(name.c_str(), size, style, Gdiplus::UnitPixel,
                                                embedded_.get());
    if (face.font->GetLastStatus() != Gdiplus::Ok) {
      face.font.reset();
    } else if (embedded->em_height != 0) {
      face.ascent_ratio =
          static_cast<float>(embedded->cell_ascent) / static_cast<float>(embedded->em_height);
    }
  }
  if (face.font == nullptr) {
    // The family is asked for on its own before a font is made of it: GDI+ hands out a font for a
    // family it does not have, silently drawn in a substitute, so a font's own status cannot tell a
    // face from a stand-in -- and a stand-in that answered for a run would make every family look
    // installed. A family the installed collection does not hold is not a face at all, and the chain
    // moves on.
    Gdiplus::FontFamily installed(name.c_str());
    if (!installed.IsAvailable()) {
      return nullptr;
    }
    const UINT16 em_units = installed.GetEmHeight(style);
    if (em_units == 0) {
      return nullptr;
    }
    face.font = std::make_unique<Gdiplus::Font>(name.c_str(), size, style, Gdiplus::UnitPixel);
    if (face.font->GetLastStatus() != Gdiplus::Ok) {
      return nullptr;
    }
    face.ascent_ratio =
        static_cast<float>(installed.GetCellAscent(style)) / static_cast<float>(em_units);
  }
  Gdiplus::Font* const raw = face.font.get();
  faces_.emplace(key, std::move(face));
  return raw;
}

Gdiplus::Font* GdiPlusFonts::face_for(const GlyphRunItem& run, std::string_view text,
                                      bool* fell_back) {
  if (fell_back != nullptr) {
    *fell_back = false;
  }
  if (text.empty() || !std::isfinite(run.size_dip) || !(run.size_dip > 0.0f)) {
    return nullptr;
  }
  const int style = (run.bold ? Gdiplus::FontStyleBold : 0) |
                    (run.italic ? Gdiplus::FontStyleItalic : 0);

  // The chain: the face the document asked for -- its embedded file under the name the file carries,
  // or an installed family of the name it wrote -- and then the fallbacks. A candidate that is not
  // there is not a candidate; one that is there but cannot map every character of the run is passed
  // over, because a face without the glyphs draws boxes where the text should be. Neither is a
  // registration GDI refused, under either spelling: resolution never answers with it.
  std::vector<std::pair<std::wstring, bool>> candidates;  // (family, is the face the run asked for)
  if (const EmbeddedFont* const embedded = embedded_for(run.font_family);
      embedded != nullptr && embedded->mem_handle != nullptr && !embedded->resolved.empty()) {
    candidates.emplace_back(embedded->resolved, true);
  }
  const std::wstring requested = decode_run_text(run.font_family).text;
  if (!requested.empty()) {
    candidates.emplace_back(requested, true);
  }
  // A name that declares its style gets the installed stand-in for that style before the
  // generics: the chain below always opens with a sans face, which would set a Song title in a
  // Hei one.
  const std::string stand_in = ofd::render::style_stand_in(run.font_family);
  if (!stand_in.empty()) {
    candidates.emplace_back(decode_run_text(stand_in).text, false);
  }
  for (const wchar_t* fallback : kFallbackFamilies) {
    candidates.emplace_back(fallback, false);
  }

  Gdiplus::Font* last = nullptr;
  for (const std::pair<std::wstring, bool>& candidate : candidates) {
    Gdiplus::Font* const face = font_for(candidate.first, run.size_dip, style);
    if (face == nullptr) {
      continue;
    }
    last = face;
    if (covers(candidate.first, text)) {
      if (!candidate.second) {
        if (fell_back != nullptr) {
          *fell_back = true;
        }
        ++degraded_count_;
      }
      return face;
    }
  }

  // Nothing maps every character of the run. The last face that exists draws what it can -- which is
  // still more than dropping the run, and the same answer the Direct2D renderer gives -- and the run
  // is counted, because the document asked for a font that cannot draw it.
  if (last != nullptr) {
    if (fell_back != nullptr) {
      *fell_back = true;
    }
    ++degraded_count_;
  }
  return last;
}

float GdiPlusFonts::ascent_dip(const Gdiplus::Font* face) const {
  if (face == nullptr) {
    return 0.0f;
  }
  for (const std::pair<const FaceKey, Face>& entry : faces_) {
    if (entry.second.font.get() == face) {
      return face->GetSize() * entry.second.ascent_ratio;
    }
  }
  return 0.0f;
}

bool GdiPlusFonts::covers(std::wstring_view family, std::string_view text) {
  const std::pair<std::wstring, std::string> key{std::wstring(family), std::string(text)};
  const std::map<std::pair<std::wstring, std::string>, bool>::iterator known = coverage_.find(key);
  if (known != coverage_.end()) {
    return known->second;
  }
  const bool answer = check_coverage(family, text);
  if (coverage_.size() < kMaxCoverageEntries) {
    coverage_.emplace(key, answer);
  }
  return answer;
}

bool GdiPlusFonts::check_coverage(std::wstring_view family, std::string_view text) {
  if (check_dc_ == nullptr) {
    check_dc_ = ::CreateCompatibleDC(nullptr);
    if (check_dc_ == nullptr) {
      // With no device context there is no way to ask, and the face the candidate names is a better
      // answer than moving down a chain on a question that could not be put.
      return true;
    }
  }
  const std::wstring name(family);
  const HFONT font =
      ::CreateFontW(-kCheckFontHeight, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                    OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                    DEFAULT_PITCH | FF_DONTCARE, name.c_str());
  if (font == nullptr) {
    return true;
  }
  const HGDIOBJ previous = ::SelectObject(check_dc_, font);
  bool covered = true;
  // The question is about the candidate's own face, which is why an embedded font is registered with
  // GDI as well as with the private collection: a family GDI cannot see is replaced by one it can,
  // and the glyphs it would then report are the substitute's. A family that only GDI+ holds never
  // reaches this call as a candidate of its own -- face_for() leaves it to the chain -- so what is
  // selected here is the face the candidate names.
  const RunText wide = decode_run_text(text);
  if (!wide.text.empty()) {
    std::vector<WORD> indices(wide.text.size(), 0);
    const int mapped = ::GetGlyphIndicesW(check_dc_, wide.text.c_str(),
                                          static_cast<int>(wide.text.size()), indices.data(),
                                          GGI_MARK_NONEXISTING_GLYPHS);
    if (mapped > 0) {
      covered = std::none_of(indices.begin(), indices.end(),
                             [](WORD index) { return index == kNoGlyph; });
    }
  }
  ::SelectObject(check_dc_, previous);
  ::DeleteObject(font);
  return covered;
}

void GdiPlusFonts::reset() {
  // The faces were made from the collection, so they go before it does; the byte copies are what the
  // collection read the fonts out of, so they go after it. GDI's own resource goes between the two:
  // it was made from the same bytes, and nothing may keep reading them once this returns.
  faces_.clear();
  coverage_.clear();
  for (const std::unique_ptr<EmbeddedFont>& held : embedded_fonts_) {
    if (held->mem_handle != nullptr) {
      ::RemoveFontMemResourceEx(held->mem_handle);
      held->mem_handle = nullptr;
    }
  }
  embedded_.reset();
  embedded_fonts_.clear();
  degraded_count_ = 0;
}

}  // namespace ofd::render
