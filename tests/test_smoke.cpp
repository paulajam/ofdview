#include <pugixml.hpp>
#include <zlib.h>

#include <string>

#include "test_framework.hpp"

TEST(core_smoke_ok) { CHECK_EQ(1 + 1, 2); }

TEST(deps_zlib_linked) {
  const char s[] = "123456789";
  CHECK_EQ((unsigned)::crc32(0L, (const Bytef*)s, 9), 0xCBF43926u);
}

TEST(deps_pugixml_linked) {
  pugi::xml_document doc;
  REQUIRE(doc.load_string("<a x='1'/>"));
  CHECK_EQ(doc.child("a").attribute("x").as_int(), 1);
}

TEST(harness_compares_c_strings_by_text) {
  // Two separate buffers holding the same text are the same string. Comparing the two pointers
  // instead is how a CHECK_EQ on C strings reports a false failure -- or, when the compiler
  // merged two literals, a false pass.
  char first[] = "same text";
  char second[] = "same text";
  CHECK_EQ(static_cast<const char*>(first), static_cast<const char*>(second));
  CHECK_EQ(static_cast<const char*>(first), "same text");
  // A string with a value can be compared with a C string either way round.
  const std::string owned("same text");
  CHECK_EQ(owned, "same text");
  CHECK_EQ("same text", owned);
}
