// The `name` table a subset can lose, and the copy that answers a family again: a font is a
// directory of tables, so the tests read the copy back the way a text engine would -- by its
// directory and the table that names the family -- and never by asking what one particular loader
// happens to accept.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "ofd_fixture.hpp"
#include "render/font_name.hpp"
#include "test_framework.hpp"

namespace {

using Table = std::pair<std::uint32_t, std::vector<std::byte>>;

constexpr std::uint32_t tag(char a, char b, char c, char d) {
  return (static_cast<std::uint32_t>(a) << 24) | (static_cast<std::uint32_t>(b) << 16) |
         (static_cast<std::uint32_t>(c) << 8) | static_cast<std::uint32_t>(d);
}

std::uint16_t read_u16(const std::vector<std::byte>& bytes, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint32_t>(bytes[at]) << 8) |
                                    static_cast<std::uint32_t>(bytes[at + 1]));
}

std::uint32_t read_u32(const std::vector<std::byte>& bytes, std::size_t at) {
  return (static_cast<std::uint32_t>(read_u16(bytes, at)) << 16) |
         static_cast<std::uint32_t>(read_u16(bytes, at + 2));
}

// Every table of a font file, by tag: what the directory says, and the bytes it points at.
std::vector<Table> read_tables(const std::vector<std::byte>& font) {
  std::vector<Table> tables;
  REQUIRE(font.size() >= 12);
  const std::size_t count = read_u16(font, 4);
  for (std::size_t index = 0; index < count; ++index) {
    const std::size_t record = 12 + 16 * index;
    REQUIRE(record + 16 <= font.size());
    const std::size_t offset = read_u32(font, record + 8);
    const std::size_t length = read_u32(font, record + 12);
    REQUIRE(offset + length <= font.size());
    tables.emplace_back(read_u32(font, record),
                        std::vector<std::byte>(font.begin() + static_cast<std::ptrdiff_t>(offset),
                                               font.begin() + static_cast<std::ptrdiff_t>(offset) +
                                                   static_cast<std::ptrdiff_t>(length)));
  }
  return tables;
}

std::size_t find_table_offset(const std::vector<std::byte>& font, std::uint32_t wanted) {
  REQUIRE(font.size() >= 12);
  const std::size_t count = read_u16(font, 4);
  for (std::size_t index = 0; index < count; ++index) {
    const std::size_t record = 12 + 16 * index;
    REQUIRE(record + 16 <= font.size());
    if (read_u32(font, record) == wanted) {
      return read_u32(font, record + 8);
    }
  }
  return font.size();
}

}  // namespace

TEST(font_name_reads_the_family_a_file_carries) {
  // The fixture that names itself, and the one that does not: what a text engine would look up.
  CHECK_EQ(ofd::render::font_family_name(ofd::test::make_minimal_ttf_without_cmap()),
           std::string("Test Sans"));
  CHECK(ofd::render::font_family_name(ofd::test::make_minimal_ttf_without_name()).empty());
}

TEST(font_name_leaves_a_file_that_names_itself_alone) {
  // Nothing to write: a second `name` table would leave two answers to one question.
  const std::vector<std::byte> plain = ofd::test::make_minimal_ttf_without_cmap();
  CHECK(ofd::render::font_with_family_name(plain, "Something Else").empty());
  // And nothing to write it with.
  CHECK(ofd::render::font_with_family_name(ofd::test::make_minimal_ttf_without_name(), "").empty());
}

TEST(font_name_adds_a_family_to_a_file_that_has_none) {
  const std::vector<std::byte> plain = ofd::test::make_minimal_ttf_without_name();
  const std::vector<std::byte> named =
      ofd::render::font_with_family_name(plain, "Ofd Inject Sans");
  REQUIRE(!named.empty());

  // The file now names the family it was given.
  CHECK_EQ(ofd::render::font_family_name(named), std::string("Ofd Inject Sans"));

  // One table more than before, in tag order, and every table that was there is still there byte for
  // byte -- `head` excepted, whose checkSumAdjustment is a function of the whole file.
  const std::vector<Table> before = read_tables(plain);
  const std::vector<Table> after = read_tables(named);
  REQUIRE(after.size() == before.size() + 1);
  for (std::size_t index = 1; index < after.size(); ++index) {
    CHECK(after[index - 1].first < after[index].first);
  }
  for (const Table& table : before) {
    const auto found =
        std::find_if(after.begin(), after.end(), [&table](const Table& candidate) {
          return candidate.first == table.first;
        });
    REQUIRE(found != after.end());
    if (table.first == tag('h', 'e', 'a', 'd')) {
      REQUIRE(found->second.size() == table.second.size());
      CHECK(std::equal(table.second.begin(), table.second.begin() + 8, found->second.begin()));
      CHECK(std::equal(table.second.begin() + 12, table.second.end(),
                       found->second.begin() + 12));
      // Written, not left as the zero it was copied with.
      CHECK(std::any_of(found->second.begin() + 8, found->second.begin() + 12,
                        [](const std::byte byte) { return byte != std::byte{0}; }));
    } else {
      CHECK(found->second == table.second);
    }
  }

  // The whole file sums to the magic number every sfnt reader checks: the adjustment is right,
  // which is what makes the copy a font rather than a pile of tables.
  std::uint32_t sum = 0;
  for (std::size_t at = 0; at < named.size(); at += 4) {
    std::uint32_t word = 0;
    for (std::size_t byte = 0; byte < 4; ++byte) {
      word <<= 8;
      if (at + byte < named.size()) {
        word |= static_cast<std::uint32_t>(named[at + byte]);
      }
    }
    sum += word;
  }
  CHECK_EQ(sum, std::uint32_t{0xB1B0AFBAu});
}

TEST(font_name_replaces_a_name_table_that_names_nothing) {
  // A file whose `name` table exists but holds no family record is as good as one without it. The
  // fixture's first record is its family; asking it something else leaves the table in place with no
  // family to answer, which is the shape a broken generator leaves behind.
  std::vector<std::byte> font = ofd::test::make_minimal_ttf_without_cmap();
  const std::size_t name_table = find_table_offset(font, tag('n', 'a', 'm', 'e'));
  REQUIRE(name_table + 6 + 12 <= font.size());
  font[name_table + 6 + 6] = std::byte{0};  // nameID 1 -> 0, which is a copyright notice
  font[name_table + 6 + 7] = std::byte{9};
  CHECK(ofd::render::font_family_name(font).empty());

  const std::vector<std::byte> named = ofd::render::font_with_family_name(font, "Ofd Inject Sans");
  REQUIRE(!named.empty());
  CHECK_EQ(ofd::render::font_family_name(named), std::string("Ofd Inject Sans"));
  // Replaced, not added to: one `name` table, as every reader expects.
  const std::vector<Table> tables = read_tables(named);
  CHECK_EQ(std::count_if(tables.begin(), tables.end(),
                         [](const Table& table) { return table.first == tag('n', 'a', 'm', 'e'); }),
           std::ptrdiff_t{1});
}

TEST(font_name_reads_nothing_from_bytes_that_are_not_a_font) {
  const std::vector<std::byte> junk = {std::byte{'n'}, std::byte{'o'}, std::byte{'t'}};
  CHECK(ofd::render::font_family_name(junk).empty());
  CHECK(ofd::render::font_with_family_name(junk, "Whatever").empty());

  // A directory that points past the end of the file is not one to copy either.
  std::vector<std::byte> truncated = ofd::test::make_minimal_ttf_without_name();
  truncated.resize(40);
  CHECK(ofd::render::font_with_family_name(truncated, "Whatever").empty());
}
