#include "ofd/schema/read.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ofd/numbers.hpp"

namespace ofd::schema {
namespace {

std::string quoted(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 2);
  out.push_back('"');
  out.append(text);
  out.push_back('"');
  return out;
}

// "Page/Content/Layer/TextObject@Font": the element path a diagnostic points at.
std::string attribute_path(const Ctx& ctx, std::string_view name) {
  std::string path = ctx.path;
  path.push_back('@');
  path.append(name);
  return path;
}

void record(const Ctx& ctx, Diagnostic::Severity severity, std::string path,
            std::string message) {
  if (ctx.diagnostics != nullptr) {
    ctx.diagnostics->add(severity, std::move(path), std::move(message));
  }
}

// Records `text is not ...` at the attribute's path. `expected` says what the reader wanted.
void record_unreadable(const Ctx& ctx, std::string_view name, std::string_view text,
                       std::string_view expected) {
  record(ctx, Diagnostic::Severity::Warning, attribute_path(ctx, name),
         quoted(text) + " is not " + std::string(expected));
}

// One token at a time, with ',' as an alternative separator. `used_comma` is set when one was
// seen, which the caller reports as a Legacy spelling rather than a broken value.
bool split_components(std::string_view text, std::vector<std::string_view>& tokens,
                      bool& used_comma) {
  tokens.clear();
  used_comma = false;
  std::size_t index = 0;
  while (index < text.size()) {
    while (index < text.size() && (numbers::is_space(text[index]) || text[index] == ',')) {
      if (text[index] == ',') {
        used_comma = true;
      }
      ++index;
    }
    if (index >= text.size()) {
      break;
    }
    std::size_t end = index;
    while (end < text.size() && !numbers::is_space(text[end]) && text[end] != ',') {
      ++end;
    }
    tokens.push_back(text.substr(index, end - index));
    index = end;
  }
  return !tokens.empty();
}

std::optional<std::vector<float>> parse_components(const Ctx& ctx, std::string_view path,
                                                   std::string_view text) {
  std::vector<std::string_view> tokens;
  bool used_comma = false;
  if (!split_components(text, tokens, used_comma)) {
    // An empty list is a value the document did not write: not an error, just no list.
    return std::nullopt;
  }
  if (used_comma) {
    record(ctx, Diagnostic::Severity::Legacy, std::string(path),
           "the standard separates an array with spaces, not commas");
  }
  std::vector<float> values;
  values.reserve(tokens.size());
  for (const std::string_view token : tokens) {
    float value = 0.0f;
    if (!parse_real(token, value)) {
      record(ctx, Diagnostic::Severity::Warning, std::string(path),
             quoted(text) + " is not a list of numbers");
      return std::nullopt;
    }
    values.push_back(value);
  }
  return values;
}

// The list a BBox/Matrix/Pos reader needs, each with its own length. A value of the wrong length
// is all-or-nothing: half a box is worse than none.
std::optional<std::vector<float>> parse_fixed_list_path(const Ctx& ctx, std::string_view path,
                                                       std::string_view text,
                                                       std::size_t expected,
                                                       std::string_view description) {
  std::vector<std::string_view> tokens;
  bool used_comma = false;
  if (!split_components(text, tokens, used_comma) || tokens.size() != expected) {
    record(ctx, Diagnostic::Severity::Warning, std::string(path),
           quoted(text) + " is not " + std::string(description));
    return std::nullopt;
  }
  std::vector<float> values;
  values.reserve(expected);
  for (const std::string_view token : tokens) {
    float value = 0.0f;
    if (!parse_real(token, value)) {
      record(ctx, Diagnostic::Severity::Warning, std::string(path),
             quoted(text) + " is not " + std::string(description));
      return std::nullopt;
    }
    values.push_back(value);
  }
  return values;
}

std::optional<std::vector<float>> parse_fixed_list(const Ctx& ctx, std::string_view name,
                                                   std::string_view text, std::size_t expected,
                                                   std::string_view description) {
  return parse_fixed_list_path(ctx, attribute_path(ctx, name), text, expected, description);
}

bool is_true(std::string_view text) {
  return text == "true" || text == "1" || text == "TRUE" || text == "True";
}

bool is_false(std::string_view text) {
  return text == "false" || text == "0" || text == "FALSE" || text == "False";
}

std::optional<std::string_view> required_raw(const Ctx& ctx, pugi::xml_node node,
                                             std::string_view name) {
  std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    record(ctx, Diagnostic::Severity::Error, attribute_path(ctx, name),
           "required attribute is absent");
  }
  return text;
}

}  // namespace

void Diagnostics::add(Diagnostic::Severity severity, std::string path, std::string message) {
  if (entries_.size() < kLimit) {
    entries_.push_back(Diagnostic{severity, std::move(path), std::move(message)});
    return;
  }
  ++dropped_;
  if (entries_.size() == kLimit) {
    // The truncation entry. Its severity follows the diagnostic that overflowed, so a caller
    // filtering on Error still sees that more were raised.
    entries_.push_back(Diagnostic{severity, {}, {}});
  }
  entries_.back().severity = severity;
  entries_.back().message = "and " + std::to_string(dropped_) + " more";
}

std::size_t Diagnostics::count(Diagnostic::Severity severity) const noexcept {
  const std::size_t kept = std::min(entries_.size(), kLimit);
  return static_cast<std::size_t>(
      std::count_if(entries_.begin(), entries_.begin() + static_cast<std::ptrdiff_t>(kept),
                    [severity](const Diagnostic& entry) { return entry.severity == severity; }));
}

Ctx child_ctx(const Ctx& parent, std::string_view element, std::size_t index) {
  Ctx ctx{parent.ns, parent.diagnostics, parent.path};
  ctx.path.push_back('/');
  ctx.path.append(element);
  if (index != 0) {
    ctx.path.push_back('[');
    ctx.path.append(std::to_string(index));
    ctx.path.push_back(']');
  }
  return ctx;
}

std::optional<std::string_view> raw_attr(const Ctx&, pugi::xml_node node,
                                         std::string_view name) {
  return xml::attr(node, name);
}

std::optional<std::string> attr_string(const Ctx&, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = xml::attr(node, name);
  if (!text) {
    return std::nullopt;
  }
  return std::string(*text);
}

std::optional<float> attr_real(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  float value = 0.0f;
  if (!parse_real(*text, value)) {
    record_unreadable(ctx, name, *text, "a number");
    return std::nullopt;
  }
  return value;
}

std::optional<int> attr_int(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  int value = 0;
  if (!parse_int(*text, value)) {
    record_unreadable(ctx, name, *text, "an integer");
    return std::nullopt;
  }
  return value;
}

std::optional<bool> attr_bool(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  if (is_true(*text)) {
    return true;
  }
  if (is_false(*text)) {
    return false;
  }
  record_unreadable(ctx, name, *text, "a boolean");
  return std::nullopt;
}

std::optional<BBox> attr_box(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  const std::optional<std::vector<float>> values =
      parse_fixed_list(ctx, name, *text, 4, "\"x y w h\"");
  if (!values) {
    return std::nullopt;
  }
  return BBox{(*values)[0], (*values)[1], (*values)[2], (*values)[3]};
}

std::optional<Matrix> attr_matrix(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  const std::optional<std::vector<float>> values =
      parse_fixed_list(ctx, name, *text, 6, "six matrix numbers");
  if (!values) {
    return std::nullopt;
  }
  return Matrix{(*values)[0], (*values)[1], (*values)[2], (*values)[3], (*values)[4],
                (*values)[5]};
}

std::optional<Pos> attr_pos(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  const std::optional<std::vector<float>> values =
      parse_fixed_list(ctx, name, *text, 2, "\"x y\"");
  if (!values) {
    return std::nullopt;
  }
  return Pos{(*values)[0], (*values)[1]};
}

std::optional<std::vector<float>> attr_array(const Ctx& ctx, pugi::xml_node node,
                                             std::string_view name) {
  const std::optional<std::string_view> text = raw_attr(ctx, node, name);
  if (!text) {
    return std::nullopt;
  }
  return parse_components(ctx, attribute_path(ctx, name), *text);
}

std::optional<std::vector<float>> parse_array_text(const Ctx& ctx, std::string_view path,
                                                   std::string_view text) {
  return parse_components(ctx, path, text);
}

std::optional<BBox> parse_box_text(const Ctx& ctx, std::string_view path,
                                   std::string_view text) {
  const std::optional<std::vector<float>> values =
      parse_fixed_list_path(ctx, path, text, 4, "\"x y w h\"");
  if (!values) {
    return std::nullopt;
  }
  return BBox{(*values)[0], (*values)[1], (*values)[2], (*values)[3]};
}

std::optional<std::string> require_string(const Ctx& ctx, pugi::xml_node node,
                                          std::string_view name) {
  if (const std::optional<std::string_view> text = required_raw(ctx, node, name)) {
    return std::string(*text);
  }
  return std::nullopt;
}

std::optional<float> require_real(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  if (!required_raw(ctx, node, name)) {
    return std::nullopt;
  }
  return attr_real(ctx, node, name);
}

std::optional<int> require_int(const Ctx& ctx, pugi::xml_node node, std::string_view name) {
  if (!required_raw(ctx, node, name)) {
    return std::nullopt;
  }
  return attr_int(ctx, node, name);
}

std::string element_text(const Ctx&, pugi::xml_node node) { return xml::text(node); }

std::string element_text_exact(const Ctx&, pugi::xml_node node) { return xml::text_exact(node); }

pugi::xml_node child(const Ctx& ctx, pugi::xml_node node, std::string_view local) {
  return xml::child(node, ctx.ns, local);
}

std::vector<pugi::xml_node> children(const Ctx& ctx, pugi::xml_node node,
                                     std::string_view local) {
  return xml::children(node, ctx.ns, local);
}

bool is_ofd_element(pugi::xml_node element, std::string_view local) {
  return element.type() == pugi::node_element && xml::is_ofd_namespace(xml::ns_uri(element)) &&
         xml::local_name(element) == local;
}

}  // namespace ofd::schema
