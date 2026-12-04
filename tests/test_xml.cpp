#include "ofd_fixture.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/xml.hpp"
#include "test_framework.hpp"

using ofd::test::as_bytes;

namespace {

// The OFD namespace as a std::string so CHECK_EQ renders both sides of a
// comparison through the harness's string path.
const std::string kOfd{ofd::xml::kOfdNs};

// Loads `text` and fails the current case when load() rejects it: a fixture the
// adapter refuses must never be mistaken for a broken adapter.
void load_ok(pugi::xml_document& doc, std::string_view text) {
  std::string error = "load() did not run";
  REQUIRE(ofd::xml::load(doc, as_bytes(text), &error));
  CHECK_EQ(error, std::string());
}

// Namespace and local name as strings, for readable CHECK_EQ diagnostics.
std::string uri(pugi::xml_node n) { return std::string(ofd::xml::ns_uri(n)); }
std::string name(pugi::xml_node n) { return std::string(ofd::xml::local_name(n)); }

// Attribute value through attr(), with "<absent>" standing in for std::nullopt.
std::string attribute(pugi::xml_node n, std::string_view local) {
  const std::optional<std::string_view> value = ofd::xml::attr(n, local);
  return value ? std::string(*value) : std::string("<absent>");
}

}  // namespace

TEST(xml_accepts_every_ofd_namespace) {
  // The 2016 namespace, the 1.0 one (with or without a trailing slash) and no namespace at
  // all are the namespaces an OFD element may live in: a viewer that takes only the first
  // cannot open a Foxit export. An element with no namespace, and a foreign namespace, stay
  // out: both revisions declare one, and guessing is how a foreign document gets misread.
  const char* const documents[] = {
      "<a:Page xmlns:a=\"http://www.ofdspec.org/2016\"/>",
      "<a:Page xmlns:a=\"http://www.ofdspec.org\"/>",
      "<a:Page xmlns:a=\"http://www.ofdspec.org/\"/>",
  };
  for (const char* const text : documents) {
    pugi::xml_document doc;
    REQUIRE(ofd::xml::load(doc, as_bytes(std::string_view(text)), nullptr));
    CHECK(ofd::xml::child(doc, ofd::xml::kOfdNs, "Page") != pugi::xml_node());
  }

  pugi::xml_document foreign;
  REQUIRE(ofd::xml::load(foreign, as_bytes(std::string_view(
                                       "<a:Page xmlns:a=\"urn:not-ofd\"/>")), nullptr));
  CHECK(!ofd::xml::child(foreign, ofd::xml::kOfdNs, "Page"));
}

TEST(xml_loads_utf8_with_bom) {
  // A byte-order mark, a declaration and a non-ASCII text node: the three places
  // a BOM that is not skipped, or a wrong encoding assumption, would show up.
  pugi::xml_document doc;
  load_ok(doc, std::string("\xEF\xBB\xBF") + "<?xml version=\"1.0\" encoding=\"UTF-8\"?>" +
                   "<ofd:OFD xmlns:ofd=\"" + kOfd +
                   "\"><ofd:DocBody ID=\"1\">\xE4\xB8\xAD</ofd:DocBody></ofd:OFD>");

  const pugi::xml_node root = ofd::xml::child(doc, ofd::xml::kOfdNs, "OFD");
  REQUIRE(root);
  const pugi::xml_node body = ofd::xml::child(root, ofd::xml::kOfdNs, "DocBody");
  REQUIRE(body);
  CHECK_EQ(ofd::xml::text(body), std::string("\xE4\xB8\xAD"));  // U+4E2D
  CHECK_EQ(attribute(body, "ID"), std::string("1"));
}

TEST(xml_any_prefix_matches_ofd_ns) {
  // Real files bind the OFD namespace to arbitrary prefixes ("a:", "b:", "ofd:"),
  // so every lookup is by URI and never by the spelling of the prefix.
  pugi::xml_document doc;
  load_ok(doc, "<a:Page xmlns:a=\"" + kOfd + "\"><b:Area xmlns:b=\"" + kOfd + "\"/></a:Page>");

  const pugi::xml_node page = ofd::xml::child(doc, ofd::xml::kOfdNs, "Page");
  REQUIRE(page);
  CHECK_EQ(uri(page), kOfd);
  CHECK_EQ(name(page), std::string("Page"));

  const pugi::xml_node area = ofd::xml::child(page, ofd::xml::kOfdNs, "Area");
  REQUIRE(area);
  CHECK_EQ(uri(area), kOfd);
  CHECK_EQ(name(area), std::string("Area"));
}

TEST(xml_default_namespace_resolved) {
  pugi::xml_document doc;
  load_ok(doc, "<OFD xmlns=\"" + kOfd + "\"><Page/></OFD>");

  const pugi::xml_node root = ofd::xml::child(doc, ofd::xml::kOfdNs, "OFD");
  REQUIRE(root);
  CHECK_EQ(uri(root), kOfd);

  // The default namespace is inherited by the unprefixed child.
  const pugi::xml_node page = ofd::xml::child(root, ofd::xml::kOfdNs, "Page");
  REQUIRE(page);
  CHECK_EQ(uri(page), kOfd);
}

TEST(xml_nested_prefix_shadowing) {
  pugi::xml_document doc;
  load_ok(doc, "<ofd:OFD xmlns:ofd=\"" + kOfd +
                   "\"><ofd:Body/>"
                   "<Wrapper xmlns:ofd=\"urn:other\"><ofd:Body/></Wrapper>"
                   "</ofd:OFD>");

  const pugi::xml_node root = ofd::xml::child(doc, ofd::xml::kOfdNs, "OFD");
  REQUIRE(root);
  const pugi::xml_node outer = ofd::xml::child(root, ofd::xml::kOfdNs, "Body");
  REQUIRE(outer);
  CHECK_EQ(uri(outer), kOfd);

  // The nearest declaration wins: inside the wrapper "ofd:" is "urn:other", and
  // the wrapper itself belongs to no namespace.
  const pugi::xml_node wrapper = ofd::xml::child(root, std::string_view{}, "Wrapper");
  REQUIRE(wrapper);
  CHECK_EQ(uri(wrapper), std::string());
  CHECK(!ofd::xml::child(wrapper, ofd::xml::kOfdNs, "Body"));

  const pugi::xml_node inner =
      ofd::xml::child(wrapper, std::string_view("urn:other"), "Body");
  REQUIRE(inner);
  CHECK_EQ(uri(inner), std::string("urn:other"));
}

TEST(xml_attr_ignores_prefix) {
  pugi::xml_document doc;
  load_ok(doc, "<ofd:DocBody xmlns:ofd=\"" + kOfd +
                   "\" ofd:ID=\"42\" Name=\"x\" ofd:ID2=\"y\"/>");

  const pugi::xml_node body = ofd::xml::child(doc, ofd::xml::kOfdNs, "DocBody");
  REQUIRE(body);
  CHECK_EQ(attribute(body, "ID"), std::string("42"));
  CHECK_EQ(attribute(body, "Name"), std::string("x"));
  CHECK_EQ(attribute(body, "ID2"), std::string("y"));
  CHECK(!ofd::xml::attr(body, "Missing"));
  // A prefixed match needs the colon right before the local name, so "D2" must
  // not pick up "ofd:ID2", and a namespace binding is not an attribute value.
  CHECK(!ofd::xml::attr(body, "D2"));
  CHECK(!ofd::xml::attr(body, "ofd"));

  // When both spellings exist, the bare name wins over the prefixed one.
  pugi::xml_document both;
  load_ok(both, "<n:DocBody xmlns:n=\"urn:x\" ID=\"bare\" n:ID=\"prefixed\"/>");
  const pugi::xml_node node = ofd::xml::child(both, std::string_view("urn:x"), "DocBody");
  REQUIRE(node);
  CHECK_EQ(attribute(node, "ID"), std::string("bare"));
}

TEST(xml_decodes_entities_and_charref) {
  pugi::xml_document doc;
  load_ok(doc, "<T>&amp;&lt;&#x4E2D;</T>");

  const pugi::xml_node root = ofd::xml::child(doc, std::string_view{}, "T");
  REQUIRE(root);
  CHECK_EQ(ofd::xml::text(root), std::string("&<\xE4\xB8\xAD"));  // "&<" + U+4E2D
}

TEST(xml_doctype_ignored_not_expanded) {
  // pugixml never resolves an external entity: the DOCTYPE is skipped, the
  // reference survives verbatim and nothing touches the file system.
  pugi::xml_document doc;
  load_ok(doc, "<?xml version=\"1.0\"?>\n"
               "<!DOCTYPE ofd:OFD SYSTEM \"file:///does/not/exist.dtd\" [\n"
               "  <!ENTITY external SYSTEM \"file:///does/not/exist.txt\">\n"
               "]>\n"
               "<ofd:OFD xmlns:ofd=\"" + kOfd +
                   "\"><ofd:Note>&external;</ofd:Note></ofd:OFD>");

  const pugi::xml_node root = ofd::xml::child(doc, ofd::xml::kOfdNs, "OFD");
  REQUIRE(root);
  const pugi::xml_node note = ofd::xml::child(root, ofd::xml::kOfdNs, "Note");
  REQUIRE(note);
  CHECK_EQ(ofd::xml::text(note), std::string("&external;"));
}

TEST(xml_rejects_malformed) {
  pugi::xml_document doc;
  std::string error;
  CHECK(!ofd::xml::load(doc, as_bytes("<a><b></a>"), &error));
  CHECK(!error.empty());
  // Nothing half-parsed survives a rejection.
  CHECK(!doc.first_child());

  // A message sink is optional, and empty input is a truncated file rather than an
  // empty document.
  CHECK(!ofd::xml::load(doc, as_bytes("<a><b></a>"), nullptr));
  CHECK(!ofd::xml::load(doc, std::span<const std::byte>{}, &error));
  CHECK(!error.empty());
}

TEST(xml_rejects_non_utf8_declaration) {
  pugi::xml_document doc;
  std::string error;
  CHECK(!ofd::xml::load(doc, as_bytes("<?xml version=\"1.0\" encoding=\"GB2312\"?><a/>"), &error));
  // The message has to name both the offender and the only accepted encoding.
  CHECK(error.find("GB2312") != std::string::npos);
  CHECK(error.find("UTF-8") != std::string::npos);
  CHECK(!doc.first_child());

  // The check folds case, as XML does for encoding names.
  pugi::xml_document accepted;
  load_ok(accepted, "<?xml version=\"1.0\" encoding=\"utf-8\"?><a/>");
}

TEST(xml_children_filters_by_ns) {
  pugi::xml_document doc;
  load_ok(doc, "<Root xmlns=\"" + kOfd +
                   "\" xmlns:o=\"urn:other\"><Item/><o:Item/><o:Other/></Root>");

  const pugi::xml_node root = ofd::xml::child(doc, ofd::xml::kOfdNs, "Root");
  REQUIRE(root);

  // Two children share the local name "Item"; only the namespace tells them apart.
  const std::vector<pugi::xml_node> ofd_items =
      ofd::xml::children(root, ofd::xml::kOfdNs, "Item");
  REQUIRE(ofd_items.size() == std::size_t{1});
  CHECK_EQ(uri(ofd_items[0]), kOfd);

  const std::vector<pugi::xml_node> other_items =
      ofd::xml::children(root, std::string_view("urn:other"), "Item");
  REQUIRE(other_items.size() == std::size_t{1});
  CHECK_EQ(uri(other_items[0]), std::string("urn:other"));
  CHECK_EQ(name(other_items[0]), std::string("Item"));

  CHECK_EQ(ofd::xml::children(root, ofd::xml::kOfdNs, "Other").size(), std::size_t{0});
}

TEST(xml_text_reads_cdata) {
  // A CDATA section is text, not an annotation: producers write text that carries '&' or '<'
  // that way, and a page whose text was dropped would still lay out -- empty.
  pugi::xml_document doc;
  load_ok(doc, "<Root><a>ab<![CDATA[ & < ]]>cd</a></Root>");

  const pugi::xml_node root = ofd::xml::child(doc, std::string_view{}, "Root");
  REQUIRE(root);
  CHECK_EQ(ofd::xml::text(ofd::xml::child(root, std::string_view{}, "a")),
           std::string("ab & < cd"));
}

TEST(xml_text_preserves_space_under_xml_space) {
  pugi::xml_document doc;
  load_ok(doc, "<Root>"
               "  <a>  pad  </a>"
               "  <b xml:space=\"preserve\">  pad  </b>"
               "  <c xml:space=\"preserve\"><d xml:space=\"default\"> pad </d></c>"
               "  <e>ab<!-- dropped -->cd</e>"
               "</Root>");

  const pugi::xml_node root = ofd::xml::child(doc, std::string_view{}, "Root");
  REQUIRE(root);

  CHECK_EQ(ofd::xml::text(ofd::xml::child(root, std::string_view{}, "a")), std::string("pad"));
  CHECK_EQ(ofd::xml::text(ofd::xml::child(root, std::string_view{}, "b")),
           std::string("  pad  "));

  // xml:space="default" turns trimming back on inside a preserved subtree.
  const pugi::xml_node c = ofd::xml::child(root, std::string_view{}, "c");
  REQUIRE(c);
  CHECK_EQ(ofd::xml::text(ofd::xml::child(c, std::string_view{}, "d")), std::string("pad"));

  // Several pcdata children (the comment is not kept under parse_default) are
  // concatenated in document order.
  CHECK_EQ(ofd::xml::text(ofd::xml::child(root, std::string_view{}, "e")), std::string("abcd"));
}

TEST(xml_text_exact_keeps_the_whitespace_text_trims) {
  // OFD's TextCode is xs:string, which preserves whitespace: a run written as " AI " relies on
  // those spaces, and its DeltaX list has an advance for each of them. text_exact is what the
  // content layer reads such an element with; text() keeps trimming for the entry names and IDs
  // that made trimming the rule.
  pugi::xml_document doc;
  load_ok(doc, "<Root><a>  pad  </a><b xml:space=\"default\">  pad  </b></Root>");

  const pugi::xml_node root = ofd::xml::child(doc, std::string_view{}, "Root");
  REQUIRE(root);
  const pugi::xml_node a = ofd::xml::child(root, std::string_view{}, "a");
  const pugi::xml_node b = ofd::xml::child(root, std::string_view{}, "b");
  REQUIRE(a);
  REQUIRE(b);

  CHECK_EQ(ofd::xml::text(a), std::string("pad"));
  CHECK_EQ(ofd::xml::text_exact(a), std::string("  pad  "));
  // An explicit xml:space changes nothing for the exact reader: it never trims.
  CHECK_EQ(ofd::xml::text_exact(b), std::string("  pad  "));
}
