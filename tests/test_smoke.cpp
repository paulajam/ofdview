#include <pugixml.hpp>
#include <zlib.h>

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
