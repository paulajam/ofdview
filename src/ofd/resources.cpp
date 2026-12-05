#include "ofd/resources.hpp"

#include <charconv>
#include <optional>
#include <cstddef>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "ofd/numbers.hpp"
#include "ofd/package.hpp"
#include "ofd/path.hpp"
#include "ofd/xml.hpp"

namespace ofd {
namespace {

using detail::package_path;
using detail::parent_dir;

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

// An attribute as an owned string, an absent one as empty.
std::string attr_string(pugi::xml_node n, std::string_view local) {
  return std::string(xml::attr(n, local).value_or(""));
}

// A boolean attribute as OFD writes it: "true" or "false" in any case, and 1 or 0, which is
// what an XML schema boolean is allowed to be. Anything else is the default, false.
bool attr_is_true(pugi::xml_node n, std::string_view local) {
  const std::optional<std::string_view> text = xml::attr(n, local);
  if (!text) {
    return false;
  }
  return ascii_iequals(*text, "true") || *text == "1";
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

// CT_Res is a choice with maxOccurs="unbounded": every table may appear any number of times and
// in any order, and generators use one table per entry -- one `Fonts` element per font, one
// `MultiMedias` element per picture. Reading only the first of each would lose all the rest, so
// each table is walked in full.
void parse_fonts(pugi::xml_node res_root, std::string_view res_dir, ResourceSet& out) {
  for (const pugi::xml_node fonts : xml::children(res_root, xml::kOfdNs, "Fonts")) {
    for (const pugi::xml_node node : xml::children(fonts, xml::kOfdNs, "Font")) {
      FontRes font;
      font.id = attr_string(node, "ID");
      if (font.id.empty()) {
        continue;
      }
      font.font_name = attr_string(node, "FontName");
      font.family_name = attr_string(node, "FamilyName");
      font.bold = attr_is_true(node, "Bold");
      font.italic = attr_is_true(node, "Italic");
      font.serif = attr_is_true(node, "Serif");
      font.fixed_width = attr_is_true(node, "FixedWidth");
      if (const std::string charset = attr_string(node, "Charset"); !charset.empty()) {
        font.charset = charset;
      }
      // CT_Font names its file with a FontFile child element, which is what generators write;
      // BaseLoc is the attribute spelling some of them use instead. The file is relative to
      // the Res document's BaseLoc directory, like every other BaseLoc here.
      std::string base_loc = xml::text(xml::child(node, xml::kOfdNs, "FontFile"));
      if (base_loc.empty()) {
        base_loc = attr_string(node, "BaseLoc");
      }
      if (!base_loc.empty()) {
        font.base_loc = package_path(res_dir, base_loc);
      }
      out.fonts[font.id] = std::move(font);
    }
  }
}

void parse_color_spaces(pugi::xml_node res_root, ResourceSet& out) {
  for (const pugi::xml_node spaces : xml::children(res_root, xml::kOfdNs, "ColorSpaces")) {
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
}

void parse_draw_params(pugi::xml_node res_root, ResourceSet& out) {
  for (const pugi::xml_node params : xml::children(res_root, xml::kOfdNs, "DrawParams")) {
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
      // Every pen field stays unset when the attribute is absent, so the parameter can stand on
      // its `Relative` for it; content.cpp walks that chain.
      const std::optional<std::string_view> dash = xml::attr(node, "DashPattern");
      if (dash && !dash->empty()) {
        param.dash_pattern = std::string(*dash);
      }
      float dash_offset = 0.0f;
      if (const std::optional<std::string_view> text = xml::attr(node, "DashOffset");
          text && parse_real(*text, dash_offset)) {
        param.dash_offset_mm = dash_offset;
      }
      float miter_limit = 0.0f;
      if (const std::optional<std::string_view> text = xml::attr(node, "MiterLimit");
          text && parse_real(*text, miter_limit)) {
        param.miter_limit = miter_limit;
      }
      if (const std::optional<std::string_view> text = xml::attr(node, "Cap"); text) {
        if (ascii_iequals(*text, "Round")) {
          param.cap = CapStyle::Round;
        } else if (ascii_iequals(*text, "Square")) {
          param.cap = CapStyle::Square;
        } else if (ascii_iequals(*text, "Butt")) {
          param.cap = CapStyle::Butt;
        }
      }
      if (const std::optional<std::string_view> text = xml::attr(node, "Join"); text) {
        if (ascii_iequals(*text, "Round")) {
          param.join = JoinStyle::Round;
        } else if (ascii_iequals(*text, "Bevel")) {
          param.join = JoinStyle::Bevel;
        } else if (ascii_iequals(*text, "Miter")) {
          param.join = JoinStyle::Miter;
        }
      }
      // The two colours are child elements of the parameter, read by the one reader that knows
      // how a CT_Color is spelled: a stamp writes its red here and paints the whole layer with it.
      param.fill_color = read_paint(node, "FillColor");
      param.stroke_color = read_paint(node, "StrokeColor");
      param.relative = attr_string(node, "Relative");
      out.draw_params[param.id] = std::move(param);
    }
  }
}

void parse_multimedias(pugi::xml_node res_root, std::string_view res_dir, ResourceSet& out) {
  for (const pugi::xml_node multimedias : xml::children(res_root, xml::kOfdNs, "MultiMedias")) {
    for (const pugi::xml_node node : xml::children(multimedias, xml::kOfdNs, "MultiMedia")) {
      MultimediaRes media;
      media.id = attr_string(node, "ID");
      if (media.id.empty()) {
        continue;
      }
      // MediaFile is relative to the Res directory, like Font@BaseLoc, and the entry it
      // resolves to is what the layout pass reads the picture from. OFD writes it as a child
      // element; some generators write the same name as an attribute.
      std::string media_file = attr_string(node, "MediaFile");
      if (media_file.empty()) {
        media_file = xml::text(xml::child(node, xml::kOfdNs, "MediaFile"));
      }
      if (!media_file.empty()) {
        media.media_file = package_path(res_dir, media_file);
      }
      out.multimedias[media.id] = std::move(media);
    }
  }
}

ResourceSet parse_res(pugi::xml_node res_root, std::string_view res_dir) {
  ResourceSet out;
  if (!res_root) {
    return out;
  }
  // The Res document's own BaseLoc names the directory its entries' BaseLocs are relative
  // to, and is itself relative to the file that declares the document. A real e-invoice
  // writes BaseLoc="Res" beside DocumentRes.xml, so qr.png resolves to
  // Doc_0/Res/qr.png instead of Doc_0/qr.png.
  const std::string base_loc = attr_string(res_root, "BaseLoc");
  const std::string dir = base_loc.empty() ? std::string(res_dir) : package_path(res_dir, base_loc);
  parse_fonts(res_root, dir, out);
  parse_color_spaces(res_root, out);
  parse_draw_params(res_root, out);
  parse_multimedias(res_root, dir, out);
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

const FontRes* ResourceSet::font(std::string_view id) const {
  const std::unordered_map<std::string, FontRes>::const_iterator found = fonts.find(std::string(id));
  return found == fonts.end() ? nullptr : &found->second;
}

const ColorSpaceRes* ResourceSet::color_space(std::string_view id) const {
  const std::unordered_map<std::string, ColorSpaceRes>::const_iterator found =
      color_spaces.find(std::string(id));
  return found == color_spaces.end() ? nullptr : &found->second;
}

const MultimediaRes* ResourceSet::multimedia(std::string_view id) const {
  const std::unordered_map<std::string, MultimediaRes>::const_iterator found =
      multimedias.find(std::string(id));
  return found == multimedias.end() ? nullptr : &found->second;
}

ResourceSet parse_resources(pugi::xml_node res_root) { return parse_res(res_root, {}); }

ResourceSet load_resources(const Package& pkg) {
  // PublicRes first, so a DocumentRes entry with the same ID replaces it. Both elements may
  // repeat: each document the package declares is read, in the order it was written, and a
  // later one replaces the entries an earlier one already holds.
  ResourceSet merged;
  for (const std::string& entry : pkg.public_res_entries()) {
    merge(merged, load_res(pkg, entry));
  }
  for (const std::string& entry : pkg.document_res_entries()) {
    merge(merged, load_res(pkg, entry));
  }
  return merged;
}

}  // namespace ofd
