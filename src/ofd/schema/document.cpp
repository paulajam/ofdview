#include "ofd/schema/document.hpp"

#include "ofd/numbers.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ofd::schema {
namespace {

bool is_element(const pugi::xml_node node) { return node.type() == pugi::node_element; }

std::optional<bool> read_bool_element(const Ctx& ctx, pugi::xml_node parent,
                                      std::string_view local) {
  const pugi::xml_node node = child(ctx, parent, local);
  if (!node) {
    return std::nullopt;
  }
  const Ctx node_ctx = child_ctx(ctx, local);
  const std::string content = element_text(node_ctx, node);
  if (content == "true" || content == "1") {
    return true;
  }
  if (content == "false" || content == "0") {
    return false;
  }
  if (ctx.diagnostics != nullptr) {
    ctx.diagnostics->add(Diagnostic::Severity::Warning, node_ctx.path,
                         "\"" + content + "\" is not a boolean");
  }
  return std::nullopt;
}

CT_Permission read_permission(const Ctx& ctx, pugi::xml_node node) {
  CT_Permission permission;
  permission.edit = read_bool_element(ctx, node, "Edit");
  permission.annot = read_bool_element(ctx, node, "Annot");
  permission.allow_export = read_bool_element(ctx, node, "Export");
  permission.signature = read_bool_element(ctx, node, "Signature");
  permission.watermark = read_bool_element(ctx, node, "Watermark");
  permission.print_screen = read_bool_element(ctx, node, "PrintScreen");
  if (const pugi::xml_node print = child(ctx, node, "Print")) {
    const Ctx print_ctx = child_ctx(ctx, "Print");
    permission.print_printable = attr_bool(print_ctx, print, "Printable");
    permission.print_copies = attr_int(print_ctx, print, "Copies");
  }
  if (const pugi::xml_node valid = child(ctx, node, "ValidPeriod")) {
    const Ctx valid_ctx = child_ctx(ctx, "ValidPeriod");
    permission.valid_start = attr_string(valid_ctx, valid, "StartDate");
    permission.valid_end = attr_string(valid_ctx, valid, "EndDate");
  }
  return permission;
}

CT_VPreferences read_view_preferences(const Ctx& ctx, pugi::xml_node node) {
  CT_VPreferences preferences;
  if (const pugi::xml_node mode = child(ctx, node, "PageMode")) {
    preferences.page_mode = element_text(child_ctx(ctx, "PageMode"), mode);
  }
  if (const pugi::xml_node layout = child(ctx, node, "PageLayout")) {
    preferences.page_layout = element_text(child_ctx(ctx, "PageLayout"), layout);
  }
  if (const pugi::xml_node tab = child(ctx, node, "TabDisplay")) {
    preferences.tab_display = element_text(child_ctx(ctx, "TabDisplay"), tab);
  }
  preferences.hide_toolbar = read_bool_element(ctx, node, "HideToolbar");
  preferences.hide_menubar = read_bool_element(ctx, node, "HideMenubar");
  preferences.hide_window_ui = read_bool_element(ctx, node, "HideWindowUI");
  if (const pugi::xml_node zoom_mode = child(ctx, node, "ZoomMode")) {
    preferences.zoom_mode = element_text(child_ctx(ctx, "ZoomMode"), zoom_mode);
  } else if (const pugi::xml_node zoom = child(ctx, node, "Zoom")) {
    // `Zoom` is an element whose text is the factor, not an attribute.
    const Ctx zoom_ctx = child_ctx(ctx, "Zoom");
    float value = 0.0f;
    if (parse_real(element_text(zoom_ctx, zoom), value)) {
      preferences.zoom = value;
    } else if (ctx.diagnostics != nullptr) {
      ctx.diagnostics->add(Diagnostic::Severity::Warning, zoom_ctx.path,
                           "the zoom factor is not a number");
    }
  }
  return preferences;
}

std::optional<CT_Bookmark> read_bookmark(const Ctx& ctx, pugi::xml_node node) {
  CT_Bookmark bookmark;
  bookmark.name = require_string(ctx, node, "Name").value_or("");
  if (const pugi::xml_node dest = child(ctx, node, "Dest")) {
    bookmark.dest = read_dest(child_ctx(ctx, "Dest"), dest);
  }
  if (bookmark.name.empty() && !bookmark.dest) {
    return std::nullopt;
  }
  return bookmark;
}

CT_OutlineElem read_outline_elem(const Ctx& ctx, pugi::xml_node node, int depth = 0) {
  CT_OutlineElem elem;
  elem.title = require_string(ctx, node, "Title").value_or("");
  elem.count = attr_int(ctx, node, "Count");
  elem.expanded = attr_bool(ctx, node, "Expanded").value_or(true);
  if (const pugi::xml_node actions = child(ctx, node, "Actions")) {
    const Ctx actions_ctx = child_ctx(ctx, "Actions");
    const std::vector<pugi::xml_node> nodes = children(actions_ctx, actions, "Action");
    for (std::size_t index = 0; index < nodes.size(); ++index) {
      elem.actions.push_back(
          read_action(child_ctx(actions_ctx, "Action", index + 1), nodes[index]));
    }
  }
  if (depth < 64) {
    const std::vector<pugi::xml_node> children_nodes = children(ctx, node, "OutlineElem");
    for (std::size_t index = 0; index < children_nodes.size(); ++index) {
      elem.children.push_back(
          read_outline_elem(child_ctx(ctx, "OutlineElem", index + 1), children_nodes[index],
                            depth + 1));
    }
  }
  return elem;
}

bool is_document_root(pugi::xml_node root) {
  return root.type() == pugi::node_element && xml::is_ofd_namespace(xml::ns_uri(root)) &&
         xml::local_name(root) == "Document";
}

}  // namespace

Document parse_document(const Ctx& ctx, pugi::xml_node root) {
  if (!is_document_root(root)) {
    throw SchemaError("ofd schema: root is not an ofd:Document element");
  }
  Document document;
  for (pugi::xml_node child_node = root.first_child(); child_node;
       child_node = child_node.next_sibling()) {
    if (!is_element(child_node) || !xml::is_ofd_namespace(xml::ns_uri(child_node))) {
      continue;
    }
    const std::string_view local = xml::local_name(child_node);
    const Ctx child_context = child_ctx(ctx, local);
    if (local == "CommonData") {
      for (pugi::xml_node node = child_node.first_child(); node; node = node.next_sibling()) {
        if (!is_element(node) || !xml::is_ofd_namespace(xml::ns_uri(node))) {
          continue;
        }
        const std::string_view name = xml::local_name(node);
        const Ctx node_ctx = child_ctx(child_context, name);
        if (name == "MaxUnitID") {
          int value = 0;
          if (parse_int(element_text(node_ctx, node), value) && value >= 0) {
            document.common_data.max_unit_id = static_cast<std::uint32_t>(value);
          } else if (node_ctx.diagnostics != nullptr) {
            node_ctx.diagnostics->add(Diagnostic::Severity::Warning, node_ctx.path,
                                      "the unit ID is not a number");
          }
        } else if (name == "PageArea") {
          document.common_data.has_page_area = true;
          document.common_data.page_area = read_page_area(node_ctx, node);
        } else if (name == "PublicRes" || name == "DocumentRes") {
          ResRef reference;
          reference.loc = element_text(node_ctx, node);
          if (reference.loc.empty()) {
            continue;
          }
          if (std::optional<std::string> base_loc = attr_string(node_ctx, node, "BaseLoc")) {
            if (node_ctx.diagnostics != nullptr) {
              node_ctx.diagnostics->add(Diagnostic::Severity::Legacy,
                                        node_ctx.path + "@BaseLoc",
                                        "the schema gives this element no BaseLoc; its text is "
                                        "the entry name");
            }
            reference.base_loc = std::move(*base_loc);
          }
          if (name == "PublicRes") {
            document.common_data.public_res.push_back(std::move(reference));
          } else {
            document.common_data.document_res.push_back(std::move(reference));
          }
        } else if (name == "TemplatePage") {
          TemplatePageRef reference;
          reference.id = require_string(node_ctx, node, "ID").value_or("");
          reference.name = attr_string(node_ctx, node, "Name");
          if (const std::optional<std::string> z_order = attr_string(node_ctx, node, "ZOrder")) {
            if (ascii_iequals(*z_order, "Foreground")) {
              reference.z_order = TemplateOrder::Foreground;
            } else if (ascii_iequals(*z_order, "Background")) {
              reference.z_order = TemplateOrder::Background;
            } else if (ascii_iequals(*z_order, "Body")) {
              // 表 13 describes this the same way a layer's Type is described, and a page's own
              // `Template@ZOrder` is read the same way: `Body` is the body slot, a compatibility
              // spelling the schema does not enumerate.
              if (node_ctx.diagnostics != nullptr) {
                node_ctx.diagnostics->add(Diagnostic::Severity::Legacy,
                                         node_ctx.path + "@ZOrder",
                                         "Document.xsd gives ZOrder Background and Foreground; Body "
                                         "is what a generator writes for the body slot");
              }
              reference.z_order = TemplateOrder::Body;
            } else {
              // A slot the schema does not name is read as the default, and reported so a host
              // can see the document is not writing the standard.
              if (node_ctx.diagnostics != nullptr) {
                node_ctx.diagnostics->add(Diagnostic::Severity::Legacy,
                                         node_ctx.path + "@ZOrder",
                                         "\"" + *z_order + "\" is read as Background");
              }
              reference.z_order = TemplateOrder::Background;
            }
          }
          reference.base_loc = require_string(node_ctx, node, "BaseLoc").value_or("");
          if (!reference.id.empty() && !reference.base_loc.empty()) {
            document.common_data.template_pages.push_back(std::move(reference));
          }
        } else if (name == "DefaultCS") {
          const std::string value = element_text(node_ctx, node);
          if (!value.empty()) {
            document.common_data.default_cs = value;
          }
        }
      }
    } else if (local == "Pages") {
      const std::vector<pugi::xml_node> nodes = children(child_context, child_node, "Page");
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        const Ctx page_ctx = child_ctx(child_context, "Page", index + 1);
        PageRef reference;
        reference.id = require_string(page_ctx, nodes[index], "ID").value_or("");
        reference.base_loc = require_string(page_ctx, nodes[index], "BaseLoc").value_or("");
        document.pages.push_back(std::move(reference));
      }
    } else if (local == "Outlines") {
      const std::vector<pugi::xml_node> nodes = children(child_context, child_node, "OutlineElem");
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        document.outlines.push_back(
            read_outline_elem(child_ctx(child_context, "OutlineElem", index + 1), nodes[index]));
      }
    } else if (local == "Permissions") {
      document.permissions = read_permission(child_context, child_node);
    } else if (local == "Actions") {
      const std::vector<pugi::xml_node> nodes = children(child_context, child_node, "Action");
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        document.actions.push_back(
            read_action(child_ctx(child_context, "Action", index + 1), nodes[index]));
      }
    } else if (local == "VPreferences") {
      document.view_preferences = read_view_preferences(child_context, child_node);
    } else if (local == "Bookmarks") {
      const std::vector<pugi::xml_node> nodes = children(child_context, child_node, "Bookmark");
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        if (std::optional<CT_Bookmark> bookmark =
                read_bookmark(child_ctx(child_context, "Bookmark", index + 1), nodes[index])) {
          document.bookmarks.push_back(std::move(*bookmark));
        }
      }
    } else if (local == "Annotations" || local == "CustomTags" || local == "Attachments" ||
               local == "Extensions") {
      const std::string entry = element_text(child_context, child_node);
      if (entry.empty()) {
        continue;
      }
      if (local == "Annotations") {
        document.annotations = entry;
      } else if (local == "CustomTags") {
        document.custom_tags = entry;
      } else if (local == "Attachments") {
        document.attachments = entry;
      } else {
        document.extensions = entry;
      }
    }
  }
  return document;
}

Document parse_document(pugi::xml_node root, Diagnostics* diagnostics) {
  if (!is_document_root(root)) {
    throw SchemaError("ofd schema: root is not an ofd:Document element");
  }
  Ctx ctx;
  ctx.diagnostics = diagnostics;
  ctx.path = "Document";
  return parse_document(ctx, root);
}

}  // namespace ofd::schema
