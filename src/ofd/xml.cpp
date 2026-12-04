#include "ofd/xml.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace ofd::xml {
namespace {

// pugixml's own parser has no depth limit, so namespace and xml:space lookups
// bound their ancestor walk instead: a hostile document cannot make a single query
// cost more than kMaxScopeDepth element visits.
constexpr std::size_t kMaxScopeDepth = 256;

constexpr std::string_view kXmlns = "xmlns";
constexpr std::string_view kXmlnsPrefix = "xmlns:";
constexpr std::string_view kXmlSpace = "xml:space";

std::string_view prefix_of(std::string_view name) {
  const std::size_t colon = name.find(':');
  return colon == std::string_view::npos ? std::string_view{} : name.substr(0, colon);
}

// True when the attribute name `name` is an xmlns declaration binding `prefix`
// (the empty prefix meaning the default namespace, declared as plain "xmlns").
bool declares(std::string_view name, std::string_view prefix) {
  if (prefix.empty()) {
    return name == kXmlns;
  }
  return name.size() == kXmlnsPrefix.size() + prefix.size() &&
         name.starts_with(kXmlnsPrefix) && name.substr(kXmlnsPrefix.size()) == prefix;
}

// An xmlns declaration is a namespace binding, not a value a caller can ask for.
bool is_namespace_declaration(std::string_view name) {
  return name == kXmlns || name.starts_with(kXmlnsPrefix);
}

// Walks from `n` up to the root, returning the first (i.e. nearest) declaration of
// `prefix`. The returned view points into the attribute's own storage.
std::string_view declared_namespace(pugi::xml_node n, std::string_view prefix) {
  std::size_t depth = 0;
  for (pugi::xml_node scope = n; scope && depth < kMaxScopeDepth;
       scope = scope.parent(), ++depth) {
    for (pugi::xml_attribute declaration = scope.first_attribute(); declaration;
         declaration = declaration.next_attribute()) {
      if (declares(declaration.name(), prefix)) {
        return declaration.value();
      }
    }
  }
  return {};
}

bool matches(pugi::xml_node n, std::string_view ns, std::string_view local) {
  if (local_name(n) != local) {
    return false;
  }
  const std::string_view uri = ns_uri(n);
  // An OFD lookup accepts every namespace an OFD element may live in; anything else is
  // matched exactly, so a caller can still ask for a foreign namespace on purpose.
  return ns == kOfdNs ? is_ofd_namespace(uri) : uri == ns;
}

bool is_xml_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

void trim(std::string& value) {
  std::size_t begin = 0;
  while (begin < value.size() && is_xml_space(value[begin])) {
    ++begin;
  }
  std::size_t end = value.size();
  while (end > begin && is_xml_space(value[end - 1])) {
    --end;
  }
  value.erase(end);
  value.erase(0, begin);
}

// xml:space is inherited, so an element is preserving when its nearest declaration
// says "preserve"; any other value ends the scope.
bool preserves_space(pugi::xml_node n) {
  std::size_t depth = 0;
  for (pugi::xml_node scope = n; scope && depth < kMaxScopeDepth;
       scope = scope.parent(), ++depth) {
    for (pugi::xml_attribute attribute = scope.first_attribute(); attribute;
         attribute = attribute.next_attribute()) {
      if (std::string_view(attribute.name()) == kXmlSpace) {
        return std::string_view(attribute.value()) == "preserve";
      }
    }
  }
  return false;
}

char ascii_lower(char c) {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool ascii_iequals(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t index = 0; index < a.size(); ++index) {
    if (ascii_lower(a[index]) != ascii_lower(b[index])) {
      return false;
    }
  }
  return true;
}

// pugixml keeps the <?xml ...?> declaration only when parse_declaration is set, and
// it never acts on the declared encoding once an encoding is given explicitly, so
// load() reads the declaration itself.
std::optional<std::string_view> declared_encoding(pugi::xml_document& doc) {
  for (pugi::xml_node node = doc.first_child(); node; node = node.next_sibling()) {
    if (node.type() != pugi::node_declaration) {
      continue;
    }
    if (pugi::xml_attribute encoding = node.attribute("encoding")) {
      return std::string_view(encoding.value());
    }
    return std::nullopt;
  }
  return std::nullopt;
}

}  // namespace

bool is_ofd_namespace(std::string_view ns) noexcept {
  if (ns == kOfdNs || ns == kOfdNsLegacy) {
    return true;
  }
  if (!ns.empty() && ns.back() == '/') {
    ns.remove_suffix(1);
    return ns == kOfdNs || ns == kOfdNsLegacy;
  }
  // An element with no namespace is not an OFD element: both revisions declare one, and a
  // document that declares none is not a package this layer should guess about.
  return false;
}


bool load(pugi::xml_document& out, std::span<const std::byte> bytes, std::string* err) {
  out.reset();
  if (err != nullptr) {
    err->clear();
  }

  // parse_declaration keeps the <?xml ...?> node so its encoding attribute can be
  // inspected; encoding_utf8 is what actually decodes the bytes.
  const pugi::xml_parse_result result = out.load_buffer(
      bytes.data(), bytes.size(), pugi::parse_default | pugi::parse_declaration,
      pugi::encoding_utf8);
  if (!result) {
    out.reset();
    if (err != nullptr) {
      *err = std::string("xml: ") + result.description() + " at offset " +
             std::to_string(result.offset);
    }
    return false;
  }

  // A declaration naming anything but UTF-8 would be decoded into mojibake, so it is
  // rejected instead. No declaration (or one without an encoding) means UTF-8.
  if (const std::optional<std::string_view> declared = declared_encoding(out)) {
    if (!ascii_iequals(*declared, "utf-8")) {
      // Build the message before `out` is reset: `*declared` points into it.
      const std::string message = "xml: unsupported document encoding \"" +
                                  std::string(*declared) +
                                  "\" (only UTF-8 is supported)";
      out.reset();
      if (err != nullptr) {
        *err = message;
      }
      return false;
    }
  }
  return true;
}

std::string_view local_name(pugi::xml_node n) {
  const std::string_view name = n.name();
  const std::size_t colon = name.find(':');
  return colon == std::string_view::npos ? name : name.substr(colon + 1);
}

std::string_view ns_uri(pugi::xml_node n) {
  const std::string_view name = n.name();
  if (name.empty()) {
    // Document, text, comment and empty nodes carry no name and no namespace.
    return {};
  }
  return declared_namespace(n, prefix_of(name));
}

std::optional<std::string_view> attr(pugi::xml_node n, std::string_view local) noexcept {
  if (local.empty()) {
    return std::nullopt;
  }
  // A name containing a colon is not a bare local name, so only the exact spelling
  // can match it; otherwise "prefix:local" is accepted as a fallback.
  const bool bare_local = local.find(':') == std::string_view::npos;

  std::optional<std::string_view> prefixed;
  for (pugi::xml_attribute attribute = n.first_attribute(); attribute;
       attribute = attribute.next_attribute()) {
    const std::string_view name = attribute.name();
    if (name == local) {
      return std::string_view(attribute.value());
    }
    // The colon has to sit immediately before `local`, so "xID" never matches for
    // "ID" and "D2" never matches "ofd:ID2".
    if (bare_local && !prefixed.has_value() && name.size() >= local.size() + 2 &&
        name.ends_with(local) && name[name.size() - local.size() - 1] == ':' &&
        !is_namespace_declaration(name)) {
      prefixed = std::string_view(attribute.value());
    }
  }
  return prefixed;
}

pugi::xml_node child(pugi::xml_node n, std::string_view ns, std::string_view local) noexcept {
  for (pugi::xml_node candidate = n.first_child(); candidate;
       candidate = candidate.next_sibling()) {
    if (matches(candidate, ns, local)) {
      return candidate;
    }
  }
  return pugi::xml_node();
}

std::vector<pugi::xml_node> children(pugi::xml_node n, std::string_view ns,
                                     std::string_view local) {
  std::vector<pugi::xml_node> found;
  for (pugi::xml_node candidate = n.first_child(); candidate;
       candidate = candidate.next_sibling()) {
    if (matches(candidate, ns, local)) {
      found.push_back(candidate);
    }
  }
  return found;
}

std::string text(pugi::xml_node n) {
  std::string value = text_exact(n);
  if (!preserves_space(n)) {
    trim(value);
  }
  return value;
}

std::string text_exact(pugi::xml_node n) {
  std::string value;
  for (pugi::xml_node candidate = n.first_child(); candidate;
       candidate = candidate.next_sibling()) {
    // A CDATA section is character data too: producers write a page's text through one when it
    // contains '&' or '<', and dropping it would empty the run rather than fail the parse.
    if (candidate.type() == pugi::node_pcdata || candidate.type() == pugi::node_cdata) {
      value += candidate.value();
    }
  }
  return value;
}

}  // namespace ofd::xml
