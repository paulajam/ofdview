#include "render/font_name.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ofd::render {
namespace {

using Bytes = std::span<const std::byte>;

// 'name' and 'head' as the four-byte tags an sfnt directory holds them by.
constexpr std::uint32_t kNameTag = 0x6E616D65u;
constexpr std::uint32_t kHeadTag = 0x68656164u;
// 0xB1B0AFBA: the sum every sfnt file has once `head`'s checkSumAdjustment is written.
constexpr std::uint32_t kFileMagicSum = 0xB1B0AFBAu;

std::uint16_t read_u16(Bytes bytes, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint32_t>(bytes[at]) << 8) |
                                    static_cast<std::uint32_t>(bytes[at + 1]));
}

std::uint32_t read_u32(Bytes bytes, std::size_t at) {
  return (static_cast<std::uint32_t>(read_u16(bytes, at)) << 16) |
         static_cast<std::uint32_t>(read_u16(bytes, at + 2));
}

// One directory record: where a table starts and how long it is.
struct Table {
  std::uint32_t tag{0};
  std::size_t offset{0};
  std::size_t length{0};
};

// The tables of an sfnt file, or nothing when the directory does not fit inside the bytes it
// describes.
std::vector<Table> tables_of(Bytes ttf) {
  std::vector<Table> tables;
  if (ttf.size() < 12) {
    return tables;
  }
  const std::size_t count = read_u16(ttf, 4);
  if (count == 0 || 12 + 16 * count > ttf.size()) {
    return tables;
  }
  for (std::size_t index = 0; index < count; ++index) {
    const std::size_t record = 12 + 16 * index;
    const Table table{read_u32(ttf, record), static_cast<std::size_t>(read_u32(ttf, record + 8)),
                      static_cast<std::size_t>(read_u32(ttf, record + 12))};
    if (table.offset > ttf.size() || table.length > ttf.size() - table.offset) {
      return {};
    }
    tables.push_back(table);
  }
  return tables;
}

void append_utf8(std::string& out, std::uint32_t code_point) {
  if (code_point < 0x80) {
    out.push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800) {
    out.push_back(static_cast<char>(0xC0u | (code_point >> 6)));
    out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
  } else if (code_point < 0x10000) {
    out.push_back(static_cast<char>(0xE0u | (code_point >> 12)));
    out.push_back(static_cast<char>(0x80u | ((code_point >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
  } else {
    out.push_back(static_cast<char>(0xF0u | (code_point >> 18)));
    out.push_back(static_cast<char>(0x80u | ((code_point >> 12) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((code_point >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
  }
}

// The UTF-8 a run of UTF-16 shares: what a `name` record holds once its platform is narrowed to the
// UTF-16 encodings.
std::string utf16_to_utf8(const std::uint16_t units[2]) {
  std::string out;
  std::uint32_t code_point = units[0];
  if (code_point >= 0xD800 && code_point <= 0xDBFF && units[1] >= 0xDC00 && units[1] <= 0xDFFF) {
    code_point = 0x10000u + ((code_point - 0xD800u) << 10) + (units[1] - 0xDC00u);
  } else if (code_point >= 0xD800 && code_point <= 0xDFFF) {
    code_point = 0xFFFD;  // a lone surrogate is not a character
  }
  append_utf8(out, code_point);
  return out;
}

std::string utf16_be_to_utf8(Bytes bytes) {
  std::string out;
  for (std::size_t at = 0; at + 1 < bytes.size(); at += 2) {
    std::uint16_t units[2] = {read_u16(bytes, at), 0};
    if (at + 3 < bytes.size()) {
      units[1] = read_u16(bytes, at + 2);
      if (units[0] >= 0xD800 && units[0] <= 0xDBFF && units[1] >= 0xDC00 && units[1] <= 0xDFFF) {
        out += utf16_to_utf8(units);
        at += 2;
        continue;
      }
    }
    units[1] = 0;
    out += utf16_to_utf8(units);
  }
  return out;
}

// The bytes UTF-16 BE spelling `text`: how a `name` table stores every string it holds.
std::vector<std::byte> utf8_to_utf16_be(std::string_view text) {
  std::vector<std::byte> out;
  for (std::size_t at = 0; at < text.size();) {
    const unsigned char lead = static_cast<unsigned char>(text[at]);
    std::uint32_t code_point = lead;
    std::size_t length = 1;
    if ((lead & 0xE0u) == 0xC0u) {
      code_point = lead & 0x1Fu;
      length = 2;
    } else if ((lead & 0xF0u) == 0xE0u) {
      code_point = lead & 0x0Fu;
      length = 3;
    } else if ((lead & 0xF8u) == 0xF0u) {
      code_point = lead & 0x07u;
      length = 4;
    }
    if (at + length > text.size()) {
      code_point = 0xFFFD;
      length = 1;
    } else {
      for (std::size_t follow = 1; follow < length; ++follow) {
        const unsigned char byte = static_cast<unsigned char>(text[at + follow]);
        if ((byte & 0xC0u) != 0x80u) {
          code_point = 0xFFFD;
          length = follow;
          break;
        }
        code_point = (code_point << 6) | (byte & 0x3Fu);
      }
    }
    at += length;
    if (code_point < 0x10000) {
      out.push_back(static_cast<std::byte>(code_point >> 8));
      out.push_back(static_cast<std::byte>(code_point & 0xFFu));
    } else {
      const std::uint32_t offset = code_point - 0x10000u;
      const std::uint32_t high = 0xD800u + (offset >> 10);
      const std::uint32_t low = 0xDC00u + (offset & 0x3FFu);
      for (const std::uint32_t unit : {high, low}) {
        out.push_back(static_cast<std::byte>(unit >> 8));
        out.push_back(static_cast<std::byte>(unit & 0xFFu));
      }
    }
  }
  return out;
}

// The family one `name` table names: its first family record in an encoding a text engine reads.
std::string family_in(Bytes table) {
  if (table.size() < 6) {
    return {};
  }
  const std::size_t count = read_u16(table, 2);
  const std::size_t strings = read_u16(table, 4);
  for (std::size_t index = 0; index < count; ++index) {
    const std::size_t record = 6 + 12 * index;
    if (record + 12 > table.size()) {
      return {};
    }
    const std::uint16_t platform = read_u16(table, record);
    const std::uint16_t encoding = read_u16(table, record + 2);
    const std::uint16_t name_id = read_u16(table, record + 6);
    const std::size_t length = read_u16(table, record + 8);
    const std::size_t offset = read_u16(table, record + 10);
    if (name_id != 1 || length == 0) {
      continue;
    }
    // 3/1 is Windows Unicode BMP and 3/10 Windows Unicode full; 0/3 and 0/4 are Unicode's own UTF-16
    // encodings. A Mac Roman record is a family too, but not one this code can read without a code
    // page.
    const bool wide = (platform == 3 && (encoding == 1 || encoding == 10)) ||
                      (platform == 0 && (encoding == 3 || encoding == 4));
    if (!wide || strings + offset > table.size() || length > table.size() - (strings + offset)) {
      continue;
    }
    std::string family = utf16_be_to_utf8(table.subspan(strings + offset, length));
    if (!family.empty()) {
      return family;
    }
  }
  return {};
}

void append_u16(std::vector<std::byte>& out, std::uint32_t value) {
  out.push_back(static_cast<std::byte>((value >> 8) & 0xFFu));
  out.push_back(static_cast<std::byte>(value & 0xFFu));
}

void append_u32(std::vector<std::byte>& out, std::uint32_t value) {
  append_u16(out, value >> 16);
  append_u16(out, value & 0xFFFFu);
}

void pad_to_four(std::vector<std::byte>& out) {
  while (out.size() % 4 != 0) {
    out.push_back(std::byte{0});
  }
}

// The sum an sfnt table's directory record carries: its bytes read as big-endian words, zero-padded.
std::uint32_t checksum_of(std::span<const std::byte> bytes) {
  std::uint32_t sum = 0;
  for (std::size_t at = 0; at < bytes.size(); at += 4) {
    std::uint32_t word = 0;
    for (std::size_t byte = 0; byte < 4; ++byte) {
      word <<= 8;
      if (at + byte < bytes.size()) {
        word |= static_cast<std::uint32_t>(bytes[at + byte]);
      }
    }
    sum += word;
  }
  return sum;
}

// A `name` table that answers `family` for the five records a font is looked up by: family,
// subfamily, unique identifier, full name and PostScript name.
std::vector<std::byte> name_table_for(std::string_view family) {
  const std::string full_name = std::string(family) + " Regular";
  std::string postscript(family);
  postscript.erase(std::remove(postscript.begin(), postscript.end(), ' '), postscript.end());
  postscript += "-Regular";
  const std::pair<std::uint16_t, std::string> records[] = {
      {1, std::string(family)},
      {2, std::string("Regular")},
      {3, std::string(family) + " Ofd Subset"},
      {4, full_name},
      {6, postscript},
  };
  constexpr std::uint16_t kPlatformWindows = 3;
  constexpr std::uint16_t kEncodingUnicodeBmp = 1;
  constexpr std::uint16_t kLanguageUsEnglish = 0x0409;

  std::vector<std::byte> strings;
  std::vector<std::byte> table;
  append_u16(table, 0);  // format
  append_u16(table, static_cast<std::uint32_t>(std::size(records)));
  append_u16(table,
             static_cast<std::uint32_t>(6 + 12 * std::size(records)));  // stringOffset
  for (const std::pair<std::uint16_t, std::string>& record : records) {
    append_u16(table, kPlatformWindows);
    append_u16(table, kEncodingUnicodeBmp);
    append_u16(table, kLanguageUsEnglish);
    append_u16(table, record.first);
    const std::vector<std::byte> bytes = utf8_to_utf16_be(record.second);
    append_u16(table, static_cast<std::uint32_t>(bytes.size()));
    append_u16(table, static_cast<std::uint32_t>(strings.size()));
    strings.insert(strings.end(), bytes.begin(), bytes.end());
  }
  table.insert(table.end(), strings.begin(), strings.end());
  return table;
}

}  // namespace

std::string font_family_name(std::span<const std::byte> ttf) {
  for (const Table& table : tables_of(ttf)) {
    if (table.tag == kNameTag) {
      return family_in(ttf.subspan(table.offset, table.length));
    }
  }
  return {};
}

std::vector<std::byte> font_with_family_name(std::span<const std::byte> ttf,
                                             std::string_view family) {
  if (family.empty() || !font_family_name(ttf).empty()) {
    return {};
  }
  const std::vector<Table> tables = tables_of(ttf);
  if (tables.empty()) {
    return {};
  }

  // Every table but the `name` one this file does not answer by, and then the table that answers.
  std::vector<std::pair<std::uint32_t, std::vector<std::byte>>> written;
  for (const Table& table : tables) {
    if (table.tag == kNameTag) {
      continue;
    }
    std::vector<std::byte> bytes(ttf.begin() + static_cast<std::ptrdiff_t>(table.offset),
                                 ttf.begin() + static_cast<std::ptrdiff_t>(table.offset) +
                                     static_cast<std::ptrdiff_t>(table.length));
    // `head`'s checkSumAdjustment is a function of the whole file, so it is written last: the copy
    // of the table keeps a zero there, and its directory checksum is the one the standard wants for
    // that state.
    if (table.tag == kHeadTag && bytes.size() >= 12) {
      for (std::size_t byte = 8; byte < 12; ++byte) {
        bytes[byte] = std::byte{0};
      }
    }
    written.emplace_back(table.tag, std::move(bytes));
  }
  written.emplace_back(kNameTag, name_table_for(family));
  std::sort(written.begin(), written.end(),
            [](const auto& left, const auto& right) { return left.first < right.first; });

  const std::uint16_t count = static_cast<std::uint16_t>(written.size());
  std::uint16_t entry_selector = 0;
  while (static_cast<std::uint16_t>(2u << entry_selector) <= count) {
    ++entry_selector;
  }
  const std::uint16_t search_range = static_cast<std::uint16_t>((1u << entry_selector) * 16u);
  const std::uint16_t range_shift = static_cast<std::uint16_t>(count * 16u - search_range);

  std::vector<std::byte> font;
  append_u32(font, read_u32(ttf, 0));  // sfntVersion, as the file had it: TrueType or CFF
  append_u16(font, count);
  append_u16(font, search_range);
  append_u16(font, entry_selector);
  append_u16(font, range_shift);

  std::vector<std::size_t> offsets;
  std::uint32_t offset = static_cast<std::uint32_t>(12 + 16 * count);
  for (const std::pair<std::uint32_t, std::vector<std::byte>>& table : written) {
    append_u32(font, table.first);
    append_u32(font, checksum_of(table.second));
    append_u32(font, offset);
    append_u32(font, static_cast<std::uint32_t>(table.second.size()));
    offset += static_cast<std::uint32_t>((table.second.size() + 3u) & ~std::size_t{3});
  }
  for (const std::pair<std::uint32_t, std::vector<std::byte>>& table : written) {
    offsets.push_back(font.size());
    font.insert(font.end(), table.second.begin(), table.second.end());
    pad_to_four(font);
  }

  const std::uint32_t adjustment = kFileMagicSum - checksum_of(font);
  for (std::size_t index = 0; index < written.size(); ++index) {
    if (written[index].first != kHeadTag) {
      continue;
    }
    for (std::size_t byte = 0; byte < 4; ++byte) {
      font[offsets[index] + 8 + byte] =
          static_cast<std::byte>((adjustment >> (24 - 8 * byte)) & 0xFFu);
    }
  }
  return font;
}

}  // namespace ofd::render
