#include "ofd/schema/ofd.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ofd::schema {
namespace {

std::optional<std::string> element_or_none(const Ctx& ctx, pugi::xml_node parent,
                                          std::string_view local) {
  const pugi::xml_node node = child(ctx, parent, local);
  if (!node) {
    return std::nullopt;
  }
  const std::string text = element_text(child_ctx(ctx, local), node);
  if (text.empty()) {
    return std::nullopt;
  }
  return text;
}

DocInfo read_doc_info(const Ctx& ctx, pugi::xml_node node) {
  DocInfo info;
  info.doc_id = element_text(ctx, child(ctx, node, "DocID"));
  info.title = element_or_none(ctx, node, "Title");
  info.author = element_or_none(ctx, node, "Author");
  info.subject = element_or_none(ctx, node, "Subject");
  info.abstract_text = element_or_none(ctx, node, "Abstract");
  info.creation_date = element_or_none(ctx, node, "CreationDate");
  info.mod_date = element_or_none(ctx, node, "ModDate");
  info.doc_usage = element_or_none(ctx, node, "DocUsage");
  info.cover = element_or_none(ctx, node, "Cover");
  info.creator = element_or_none(ctx, node, "Creator");
  info.creator_version = element_or_none(ctx, node, "CreatorVersion");
  if (const pugi::xml_node keywords = child(ctx, node, "Keywords")) {
    const Ctx keywords_ctx = child_ctx(ctx, "Keywords");
    for (const pugi::xml_node keyword : children(keywords_ctx, keywords, "Keyword")) {
      info.keywords.push_back(element_text(keywords_ctx, keyword));
    }
  }
  if (const pugi::xml_node custom_datas = child(ctx, node, "CustomDatas")) {
    const Ctx datas_ctx = child_ctx(ctx, "CustomDatas");
    const std::vector<pugi::xml_node> nodes = children(datas_ctx, custom_datas, "CustomData");
    for (std::size_t index = 0; index < nodes.size(); ++index) {
      const Ctx data_ctx = child_ctx(datas_ctx, "CustomData", index + 1);
      const std::string name = attr_string(data_ctx, nodes[index], "Name").value_or("");
      info.custom_datas.emplace_back(name, element_text(data_ctx, nodes[index]));
    }
  }
  return info;
}

std::string element_text_of(const Ctx& ctx, pugi::xml_node parent, std::string_view local) {
  return element_text(child_ctx(ctx, local), child(ctx, parent, local));
}

}  // namespace

OFD parse_ofd(const Ctx& ctx, pugi::xml_node root) {
  if (root.type() != pugi::node_element || !xml::is_ofd_namespace(xml::ns_uri(root)) ||
      xml::local_name(root) != "OFD") {
    throw SchemaError("ofd schema: root is not an ofd:OFD element");
  }
  OFD ofd;
  ofd.version = attr_string(ctx, root, "Version");
  ofd.doc_type = attr_string(ctx, root, "DocType");
  for (const pugi::xml_node body_node : children(ctx, root, "DocBody")) {
    const Ctx body_ctx = child_ctx(ctx, "DocBody");
    DocBody body;
    if (const pugi::xml_node info = child(body_ctx, body_node, "DocInfo")) {
      body.doc_info = read_doc_info(child_ctx(body_ctx, "DocInfo"), info);
    }
    body.doc_root = element_text_of(body_ctx, body_node, "DocRoot");
    if (const pugi::xml_node versions = child(body_ctx, body_node, "Versions")) {
      const Ctx versions_ctx = child_ctx(body_ctx, "Versions");
      const std::vector<pugi::xml_node> nodes = children(versions_ctx, versions, "Version");
      for (std::size_t index = 0; index < nodes.size(); ++index) {
        const Ctx version_ctx = child_ctx(versions_ctx, "Version", index + 1);
        VersionRef reference;
        reference.id = attr_string(version_ctx, nodes[index], "ID").value_or("");
        reference.index = attr_int(version_ctx, nodes[index], "Index").value_or(0);
        reference.current = attr_bool(version_ctx, nodes[index], "Current").value_or(false);
        reference.base_loc = require_string(version_ctx, nodes[index], "BaseLoc").value_or("");
        body.versions.push_back(std::move(reference));
      }
    }
    const std::optional<std::string> signatures = element_or_none(body_ctx, body_node, "Signatures");
    body.signatures = signatures;
    ofd.bodies.push_back(std::move(body));
  }
  return ofd;
}

OFD parse_ofd(pugi::xml_node root, Diagnostics* diagnostics) {
  if (root.type() != pugi::node_element || !xml::is_ofd_namespace(xml::ns_uri(root)) ||
      xml::local_name(root) != "OFD") {
    throw SchemaError("ofd schema: root is not an ofd:OFD element");
  }
  Ctx ctx;
  ctx.diagnostics = diagnostics;
  ctx.path = "OFD";
  return parse_ofd(ctx, root);
}

}  // namespace ofd::schema
