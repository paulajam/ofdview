#include "ofd/schema/res.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ofd::schema {
namespace {

// An entry's `ID` is what makes it referenceable; one without it is skipped, and the caller is
// told why.
std::optional<std::string> read_id(const Ctx& ctx, pugi::xml_node node) {
  std::optional<std::string> id = attr_string(ctx, node, "ID");
  if (id && id->empty()) {
    id.reset();
  }
  if (!id && ctx.diagnostics != nullptr) {
    ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@ID",
                         "an entry without an ID cannot be referenced and is skipped");
  }
  return id;
}

CT_Font read_font(const Ctx& ctx, pugi::xml_node node) {
  CT_Font font;
  font.font_name = require_string(ctx, node, "FontName").value_or("");
  font.family_name = attr_string(ctx, node, "FamilyName");
  if (const std::optional<std::string> charset = attr_string(ctx, node, "Charset")) {
    font.charset = *charset;
  }
  font.italic = attr_bool(ctx, node, "Italic").value_or(false);
  font.bold = attr_bool(ctx, node, "Bold").value_or(false);
  font.serif = attr_bool(ctx, node, "Serif").value_or(false);
  font.fixed_width = attr_bool(ctx, node, "FixedWidth").value_or(false);
  if (const pugi::xml_node file = child(ctx, node, "FontFile")) {
    const std::string text = element_text(child_ctx(ctx, "FontFile"), file);
    if (!text.empty()) {
      font.font_file = text;
    }
  } else if (std::optional<std::string> base_loc = attr_string(ctx, node, "BaseLoc")) {
    // A generator's spelling: the file as an attribute of the Font element.
    if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Legacy, ctx.path + "@BaseLoc",
                           "the standard writes a font's file as a FontFile element");
    }
    font.font_file = std::move(base_loc);
  }
  font.id = read_id(ctx, node).value_or("");
  return font;
}

CT_MultiMedia read_multimedia(const Ctx& ctx, pugi::xml_node node) {
  CT_MultiMedia media;
  media.type = require_string(ctx, node, "Type").value_or("");
  media.format = attr_string(ctx, node, "Format");
  if (const pugi::xml_node file = child(ctx, node, "MediaFile")) {
    media.media_file = element_text(child_ctx(ctx, "MediaFile"), file);
  } else if (std::optional<std::string> attribute = attr_string(ctx, node, "MediaFile")) {
    // A generator's spelling: the file as an attribute of the MultiMedia element.
    if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Legacy, ctx.path + "@MediaFile",
                           "the standard writes a media file as a MediaFile element");
    }
    media.media_file = std::move(*attribute);
  }
  media.id = read_id(ctx, node).value_or("");
  return media;
}

CT_DrawParam read_draw_param(const Ctx& ctx, pugi::xml_node node) {
  CT_DrawParam param;
  param.relative = attr_string(ctx, node, "Relative");
  param.line_width = attr_real(ctx, node, "LineWidth");
  param.dash_offset = attr_real(ctx, node, "DashOffset");
  param.miter_limit = attr_real(ctx, node, "MiterLimit");
  param.dash_pattern = attr_array(ctx, node, "DashPattern");
  if (const std::optional<std::string> cap = attr_string(ctx, node, "Cap")) {
    if (ascii_iequals(*cap, "Butt")) {
      param.cap = CapStyle::Butt;
    } else if (ascii_iequals(*cap, "Round")) {
      param.cap = CapStyle::Round;
    } else if (ascii_iequals(*cap, "Square")) {
      param.cap = CapStyle::Square;
    } else if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@Cap",
                           "\"" + *cap + "\" is not a line cap");
    }
  }
  if (const std::optional<std::string> join = attr_string(ctx, node, "Join")) {
    if (ascii_iequals(*join, "Miter")) {
      param.join = JoinStyle::Miter;
    } else if (ascii_iequals(*join, "Round")) {
      param.join = JoinStyle::Round;
    } else if (ascii_iequals(*join, "Bevel")) {
      param.join = JoinStyle::Bevel;
    } else if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path + "@Join",
                           "\"" + *join + "\" is not a line join");
    }
  }
  param.fill_color = read_color_child(ctx, node, "FillColor");
  param.stroke_color = read_color_child(ctx, node, "StrokeColor");
  param.id = read_id(ctx, node).value_or("");
  return param;
}

CT_ColorSpace read_color_space(const Ctx& ctx, pugi::xml_node node) {
  CT_ColorSpace space;
  space.type = require_string(ctx, node, "Type").value_or("");
  space.bits_per_component = attr_int(ctx, node, "BitsPerComponent").value_or(8);
  space.profile = attr_string(ctx, node, "Profile");
  if (const pugi::xml_node palette = child(ctx, node, "Palette")) {
    const Ctx palette_ctx = child_ctx(ctx, "Palette");
    const std::vector<pugi::xml_node> entries = children(palette_ctx, palette, "CV");
    for (std::size_t index = 0; index < entries.size(); ++index) {
      const Ctx entry_ctx = child_ctx(palette_ctx, "CV", index + 1);
      // Every CV keeps its position, readable or not: an `Index` counts entries, not colours.
      space.palette.push_back(
          parse_components_text(entry_ctx, entry_ctx.path, element_text(entry_ctx, entries[index])));
    }
  }
  space.id = read_id(ctx, node).value_or("");
  return space;
}

CT_VectorG read_vector_g(const Ctx& ctx, pugi::xml_node node) {
  CT_VectorG unit;
  unit.width = require_real(ctx, node, "Width").value_or(0.0f);
  unit.height = require_real(ctx, node, "Height").value_or(0.0f);
  unit.thumbnail = attr_string(ctx, node, "Thumbnail");
  unit.substitution = attr_string(ctx, node, "Substitution");
  if (const pugi::xml_node content = child(ctx, node, "Content")) {
    read_page_objects(child_ctx(ctx, "Content"), content, unit.content.objects, 0);
  }
  unit.id = read_id(ctx, node).value_or("");
  return unit;
}

}  // namespace

Res parse_res(const Ctx& ctx, pugi::xml_node root) {
  if (root.type() != pugi::node_element || !xml::is_ofd_namespace(xml::ns_uri(root)) ||
      xml::local_name(root) != "Res") {
    throw SchemaError("ofd schema: root is not an ofd:Res element");
  }
  Res res;
  res.base_loc = require_string(ctx, root, "BaseLoc").value_or("");

  for (pugi::xml_node collection = root.first_child(); collection;
       collection = collection.next_sibling()) {
    if (collection.type() != pugi::node_element ||
        !xml::is_ofd_namespace(xml::ns_uri(collection))) {
      continue;
    }
    const std::string_view local = xml::local_name(collection);
    const Ctx collection_ctx = child_ctx(ctx, local);
    if (local == "Fonts") {
      const std::vector<pugi::xml_node> nodes = children(collection_ctx, collection, "Font");
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        const Ctx font_ctx = child_ctx(collection_ctx, "Font", index + 1);
        const CT_Font font = read_font(font_ctx, nodes[index]);
        if (!font.id.empty()) {
          res.fonts.push_back(font);
        }
      }
    } else if (local == "DrawParams") {
      const std::vector<pugi::xml_node> nodes = children(collection_ctx, collection, "DrawParam");
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        const Ctx param_ctx = child_ctx(collection_ctx, "DrawParam", index + 1);
        const CT_DrawParam param = read_draw_param(param_ctx, nodes[index]);
        if (!param.id.empty()) {
          res.draw_params.push_back(param);
        }
      }
    } else if (local == "ColorSpaces") {
      const std::vector<pugi::xml_node> nodes =
          children(collection_ctx, collection, "ColorSpace");
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        const Ctx space_ctx = child_ctx(collection_ctx, "ColorSpace", index + 1);
        const CT_ColorSpace space = read_color_space(space_ctx, nodes[index]);
        if (!space.id.empty()) {
          res.color_spaces.push_back(space);
        }
      }
    } else if (local == "MultiMedias") {
      const std::vector<pugi::xml_node> nodes =
          children(collection_ctx, collection, "MultiMedia");
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        const Ctx media_ctx = child_ctx(collection_ctx, "MultiMedia", index + 1);
        const CT_MultiMedia media = read_multimedia(media_ctx, nodes[index]);
        if (!media.id.empty()) {
          res.multimedias.push_back(media);
        }
      }
    } else if (local == "CompositeGraphicUnits") {
      const std::vector<pugi::xml_node> nodes =
          children(collection_ctx, collection, "CompositeGraphicUnit");
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        const Ctx unit_ctx = child_ctx(collection_ctx, "CompositeGraphicUnit", index + 1);
        const CT_VectorG unit = read_vector_g(unit_ctx, nodes[index]);
        if (!unit.id.empty()) {
          res.composite_graphic_units.push_back(unit);
        }
      }
    }
  }
  return res;
}

Res parse_res(pugi::xml_node root, Diagnostics* diagnostics) {
  if (root.type() != pugi::node_element || !xml::is_ofd_namespace(xml::ns_uri(root)) ||
      xml::local_name(root) != "Res") {
    throw SchemaError("ofd schema: root is not an ofd:Res element");
  }
  Ctx ctx;
  ctx.diagnostics = diagnostics;
  ctx.path = "Res";
  return parse_res(ctx, root);
}

}  // namespace ofd::schema
