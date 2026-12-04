#pragma once

// Adapter over pugixml that adds the one thing pugixml deliberately leaves out:
// namespace resolution. pugixml keeps a prefixed name verbatim ("ofd:Page") and
// never expands xmlns declarations, so the queries below take a (namespace URI,
// local name) pair instead of a prefixed name and a real file cannot confuse the
// layer by choosing a different prefix.
//
// pugixml nodes stay in the interface: later parsing layers hand a node straight
// back to these helpers. Every view returned here points into the parsed
// document's own storage, so it stays valid for as long as that document lives,
// and none of these helpers copies namespace declarations around.

#include <cstddef>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "pugixml.hpp"

namespace ofd::xml {

// The OFD 2016 namespace: the one GB/T 33190-2016 spells out, and the one this layer's
// element lookups pass as `ns`.
inline constexpr std::string_view kOfdNs = "http://www.ofdspec.org/2016";

// The namespace OFD 1.0 documents use, and what a document that declares no namespace at all
// resolves to. Both are OFD: real packages come from either revision -- an invoice written by
// one vendor says "http://www.ofdspec.org/2016", a Foxit export says
// "http://www.ofdspec.org" -- and a viewer that accepts only one of them cannot open half the
// files its user has. Elements that merely share an OFD tag name under some *other* namespace
// are still not OFD.
inline constexpr std::string_view kOfdNsLegacy = "http://www.ofdspec.org";

// True for the namespaces an OFD element may live in: kOfdNs and kOfdNsLegacy, each with or
// without a trailing slash (both spellings are in the wild). An element with no namespace is
// not OFD.
bool is_ofd_namespace(std::string_view ns) noexcept;

// Error type of this layer. Nothing here throws it: load() reports a rejected
// document through its result and message, so callers get a single error channel.
struct ParseError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// Parses `bytes` as UTF-8 XML into `out`. Bytes are always decoded as UTF-8, so a
// declaration naming any other encoding is rejected instead of being decoded into
// mojibake: false for that case and for malformed XML. `*err`, when non-null, is
// cleared on success and holds a message on failure. `out` is left with no
// children on failure, so a rejected document cannot be queried by accident.
// External entities are never loaded: a DOCTYPE is skipped, and an entity
// reference to one survives verbatim.
bool load(pugi::xml_document& out, std::span<const std::byte> bytes, std::string* err);

// "ofd:Page" -> "Page"; an unprefixed name is returned unchanged.
std::string_view local_name(pugi::xml_node n);

// Namespace URI in scope for `n`, resolved against the xmlns declarations of `n`
// and of its ancestors, nearest scope winning. Empty when `n` is in no namespace,
// when its prefix is undeclared, or when it is not an element node. Ancestor walks
// stop after a bounded number of levels.
std::string_view ns_uri(pugi::xml_node n);

// Attribute value by local name, ignoring the prefix: attr(n, "ID") matches both
// ID="..." and ofd:ID="..." (the bare spelling wins when both are present). An
// xmlns declaration is a namespace binding, never a value matched here.
// std::nullopt when no such attribute exists.
std::optional<std::string_view> attr(pugi::xml_node n, std::string_view local) noexcept;

// First direct child element whose namespace URI and local name both match; an
// empty `ns` asks for an element in no namespace. Null node when there is none.
pugi::xml_node child(pugi::xml_node n, std::string_view ns, std::string_view local) noexcept;

// Every direct child element matching `ns` and `local`, in document order.
std::vector<pugi::xml_node> children(pugi::xml_node n, std::string_view ns,
                                     std::string_view local);

// The character data of `n` -- its node_pcdata and node_cdata children, concatenated
// in document order -- with leading and trailing whitespace removed. Whitespace is kept when the element is under
// xml:space="preserve", which descendants inherit (xml:space="default" ends it).
std::string text(pugi::xml_node n);

// The same character data exactly as written, whitespace included. This is for elements whose
// content is a string in the schema's own sense -- `xs:string` preserves whitespace -- and where a
// leading or trailing space carries meaning. OFD's `TextCode` is the one that matters: a run
// written as " AI " uses the spaces to set the Latin apart from the CJK, and its `DeltaX` list has
// an advance for every one of them, so trimming the text shifts every advance by a character.
std::string text_exact(pugi::xml_node n);

}  // namespace ofd::xml
