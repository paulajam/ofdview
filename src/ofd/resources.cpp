#include "ofd/resources.hpp"

#include <charconv>
#include <cstddef>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "ofd/package.hpp"
#include "ofd/xml.hpp"

namespace ofd {
namespace {

char ascii_lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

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

// Directory part of an entry name, without the separator: "Doc_0/Res/PublicRes.xml" ->
// "Doc_0/Res".
std::string parent_dir(std::string_view entry_name) {
  const std::size_t slash = entry_name.rfind('/');
  return slash == std::string_view::npos ? std::string() : std::string(entry_name.substr(0, slash));
}

// Resolves `name` against the package-relative directory `dir`; a leading separator means
// the package root. ZIP entry names only use '/', but some producers write '\' into a
// BaseLoc, so separators are normalised here.
std::string resolved_entry(std::string_view dir, std::string_view name) {
  std::string path;
  if (!name.empty() && name.front() != '/' && name.front() != '\\') {
    path.assign(dir);
    if (!path.empty() && path.back() != '/') {
      path.push_back('/');
    }
  }
  path.append(name);

  for (char& ch : path) {
    if (ch == '\\') {
      ch = '/';
    }
  }
  const std::size_t first = path.find_first_not_of('/');
  return first == std::string::npos ? std::string() : path.substr(first);
}

// An attribute as an owned string, an absent one as empty.
std::string attr_string(pugi::xml_node n, std::string_view local) {
  return std::string(xml::attr(n, local).value_or(""));
}

// Reads the whole of `text` as a number; false when it is empty or carries trailing
// characters, which is how "0.5mm" is rejected instead of read as 0.5.
bool parse_int(std::string_view text, int& out) {
  const char* const first = text.data();
  const char* const last = first + text.size();
  const std::from_chars_result result = std::from_chars(first, last, out);
  return result.ec == std::errc{} && result.ptr == last;
}

bool parse_real(std::string_view text, float& out) {
  const char* const first = text.data();
  const char* const last = first + text.size();
  const std::from_chars_result result = std::from_chars(first, last, out);
  return result.ec == std::errc{} && result.ptr == last;
}

// The colour model of a Type attribute, matched case-insensitively. Everything this
// viewer does not know -- including an absent Type -- reads as gray.
ColorSpaceType color_space_type(std::string_view type) {
  if (ascii_iequals(type, "RGB")) {
    return ColorSpaceType::Rgb;
  }
  if (ascii_iequals(type, "CMYK")) {
    return ColorSpaceType::Cmyk;
  }
  return ColorSpaceType::Gray;
}

void parse_fonts(pugi::xml_node res_root, std::string_view res_dir, ResourceSet& out) {
  const pugi::xml_node fonts = xml::child(res_root, xml::kOfdNs, "Fonts");
  for (const pugi::xml_node node : xml::children(fonts, xml::kOfdNs, "Font")) {
    FontRes font;
    font.id = attr_string(node, "ID");
    if (font.id.empty()) {
      continue;
    }
    font.font_name = attr_string(node, "FontName");
    font.family_name = attr_string(node, "FamilyName");
    const std::string base_loc = attr_string(node, "BaseLoc");
    if (!base_loc.empty()) {
      font.base_loc = resolved_entry(res_dir, base_loc);
    }
    out.fonts[font.id] = std::move(font);
  }
}

void parse_color_spaces(pugi::xml_node res_root, ResourceSet& out) {
  const pugi::xml_node spaces = xml::child(res_root, xml::kOfdNs, "ColorSpaces");
  for (const pugi::xml_node node : xml::children(spaces, xml::kOfdNs, "ColorSpace")) {
    ColorSpaceRes space;
    space.id = attr_string(node, "ID");
    if (space.id.empty()) {
      continue;
    }
    space.type = color_space_type(attr_string(node, "Type"));
    int bits = 0;
    if (parse_int(attr_string(node, "BitsPerComponent"), bits) && bits > 0) {
      space.bits = bits;
    }
    out.color_spaces[space.id] = std::move(space);
  }
}

void parse_draw_params(pugi::xml_node res_root, ResourceSet& out) {
  const pugi::xml_node params = xml::child(res_root, xml::kOfdNs, "DrawParams");
  for (const pugi::xml_node node : xml::children(params, xml::kOfdNs, "DrawParam")) {
    DrawParamRes param;
    param.id = attr_string(node, "ID");
    if (param.id.empty()) {
      continue;
    }
    float line_width = 0.0f;
    if (parse_real(attr_string(node, "LineWidth"), line_width)) {
      param.line_width_mm = line_width;
    }
    param.dash_pattern = attr_string(node, "DashPattern");
    out.draw_params[param.id] = std::move(param);
  }
}

void parse_multimedias(pugi::xml_node res_root, ResourceSet& out) {
  const pugi::xml_node multimedias = xml::child(res_root, xml::kOfdNs, "MultiMedias");
  for (const pugi::xml_node node : xml::children(multimedias, xml::kOfdNs, "MultiMedia")) {
    MultimediaRes media;
    media.id = attr_string(node, "ID");
    if (media.id.empty()) {
      continue;
    }
    media.media_file = attr_string(node, "MediaFile");
    out.multimedias[media.id] = std::move(media);
  }
}

ResourceSet parse_res(pugi::xml_node res_root, std::string_view res_dir) {
  ResourceSet out;
  if (!res_root) {
    return out;
  }
  parse_fonts(res_root, res_dir, out);
  parse_color_spaces(res_root, out);
  parse_draw_params(res_root, out);
  parse_multimedias(res_root, out);
  return out;
}

// Moves every entry of `from` into `into`, replacing the ones `into` already holds.
void merge(ResourceSet& into, ResourceSet&& from) {
  for (auto& entry : from.fonts) {
    into.fonts.insert_or_assign(entry.first, std::move(entry.second));
  }
  for (auto& entry : from.color_spaces) {
    into.color_spaces.insert_or_assign(entry.first, std::move(entry.second));
  }
  for (auto& entry : from.draw_params) {
    into.draw_params.insert_or_assign(entry.first, std::move(entry.second));
  }
  for (auto& entry : from.multimedias) {
    into.multimedias.insert_or_assign(entry.first, std::move(entry.second));
  }
}

// The tables of one resource document held at `entry_name`. A document that is missing,
// corrupt or not an `ofd:Res` document contributes nothing: a resource is never worth
// aborting a load for.
ResourceSet load_res(const Package& pkg, std::string_view entry_name) {
  if (entry_name.empty()) {
    return {};
  }
  std::vector<std::byte> bytes;
  try {
    bytes = pkg.read_entry(entry_name);
  } catch (const PackageError&) {
    return {};
  }
  pugi::xml_document doc;
  if (!xml::load(doc, bytes, nullptr)) {
    return {};
  }
  const pugi::xml_node res_root = xml::child(doc, xml::kOfdNs, "Res");
  if (!res_root) {
    return {};
  }
  return parse_res(res_root, parent_dir(entry_name));
}

}  // namespace

const FontRes* ResourceSet::font(std::string_view id) const noexcept {
  const std::unordered_map<std::string, FontRes>::const_iterator found = fonts.find(std::string(id));
  return found == fonts.end() ? nullptr : &found->second;
}

const ColorSpaceRes* ResourceSet::color_space(std::string_view id) const noexcept {
  const std::unordered_map<std::string, ColorSpaceRes>::const_iterator found =
      color_spaces.find(std::string(id));
  return found == color_spaces.end() ? nullptr : &found->second;
}

const MultimediaRes* ResourceSet::multimedia(std::string_view id) const noexcept {
  const std::unordered_map<std::string, MultimediaRes>::const_iterator found =
      multimedias.find(std::string(id));
  return found == multimedias.end() ? nullptr : &found->second;
}

ResourceSet parse_resources(pugi::xml_node res_root) { return parse_res(res_root, {}); }

ResourceSet load_resources(const Package& pkg) {
  // PublicRes first, so a DocumentRes entry with the same ID replaces it.
  ResourceSet merged = parse_res(pkg.public_res_xml(), parent_dir(pkg.public_res_entry()));
  merge(merged, load_res(pkg, pkg.document_res_entry()));
  return merged;
}

}  // namespace ofd
