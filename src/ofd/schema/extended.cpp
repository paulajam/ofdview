#include "ofd/schema/extended.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ofd::schema {
namespace {

bool is_element(const pugi::xml_node node) { return node.type() == pugi::node_element; }

bool is_root(pugi::xml_node root, std::string_view name) {
  return is_element(root) && xml::is_ofd_namespace(xml::ns_uri(root)) &&
         xml::local_name(root) == name;
}

PageAnnot read_annot(const Ctx& ctx, pugi::xml_node node) {
  PageAnnot annot;
  annot.id = attr_string(ctx, node, "ID");
  annot.type = require_string(ctx, node, "Type").value_or("");
  annot.creator = require_string(ctx, node, "Creator").value_or("");
  annot.last_mod_date = require_string(ctx, node, "LastModDate").value_or("");
  annot.visible = attr_bool(ctx, node, "Visible").value_or(true);
  annot.subtype = attr_string(ctx, node, "Subtype");
  annot.print = attr_bool(ctx, node, "Print").value_or(true);
  annot.no_zoom = attr_bool(ctx, node, "NoZoom").value_or(false);
  annot.no_rotate = attr_bool(ctx, node, "NoRotate").value_or(false);
  annot.read_only = attr_bool(ctx, node, "ReadOnly").value_or(true);
  if (const pugi::xml_node remark = child(ctx, node, "Remark")) {
    annot.remark = element_text(child_ctx(ctx, "Remark"), remark);
  }
  if (const pugi::xml_node parameters = child(ctx, node, "Parameters")) {
    const Ctx parameters_ctx = child_ctx(ctx, "Parameters");
    const std::vector<pugi::xml_node> nodes = children(parameters_ctx, parameters, "Parameter");
    for (std::size_t index = 0; index < nodes.size(); ++index) {
      const Ctx parameter_ctx = child_ctx(parameters_ctx, "Parameter", index + 1);
      const std::string name = require_string(parameter_ctx, nodes[index], "Name").value_or("");
      annot.parameters.emplace_back(name, element_text(parameter_ctx, nodes[index]));
    }
  }
  if (const pugi::xml_node appearance = child(ctx, node, "Appearance")) {
    const Ctx appearance_ctx = child_ctx(ctx, "Appearance");
    annot.appearance_boundary = attr_box(appearance_ctx, appearance, "Boundary");
    read_page_objects(appearance_ctx, appearance, annot.appearance.objects, 0);
  }
  return annot;
}

}  // namespace

AnnotationsFile parse_annotations_file(const Ctx& ctx, pugi::xml_node root) {
  if (!is_root(root, "Annotations")) {
    throw SchemaError("ofd schema: root is not an ofd:Annotations element");
  }
  AnnotationsFile file;
  const std::vector<pugi::xml_node> nodes = children(ctx, root, "Page");
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    const Ctx page_ctx = child_ctx(ctx, "Page", index + 1);
    AnnotationPageRef reference;
    reference.page_id = require_string(page_ctx, nodes[index], "PageID").value_or("");
    if (const pugi::xml_node file_loc = child(page_ctx, nodes[index], "FileLoc")) {
      reference.file_loc = element_text(child_ctx(page_ctx, "FileLoc"), file_loc);
    }
    file.pages.push_back(std::move(reference));
  }
  return file;
}

Annotations parse_annotations(const Ctx& ctx, pugi::xml_node root) {
  if (!is_root(root, "PageAnnot")) {
    throw SchemaError("ofd schema: root is not an ofd:PageAnnot element");
  }
  Annotations annotations;
  const std::vector<pugi::xml_node> nodes = children(ctx, root, "Annot");
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    annotations.annots.push_back(read_annot(child_ctx(ctx, "Annot", index + 1), nodes[index]));
  }
  return annotations;
}

Attachments parse_attachments(const Ctx& ctx, pugi::xml_node root) {
  if (!is_root(root, "Attachments")) {
    throw SchemaError("ofd schema: root is not an ofd:Attachments element");
  }
  Attachments attachments;
  const std::vector<pugi::xml_node> nodes = children(ctx, root, "Attachment");
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    const Ctx attachment_ctx = child_ctx(ctx, "Attachment", index + 1);
    CT_Attachment attachment;
    attachment.id = require_string(attachment_ctx, nodes[index], "ID").value_or("");
    attachment.name = require_string(attachment_ctx, nodes[index], "Name").value_or("");
    attachment.format = attr_string(attachment_ctx, nodes[index], "Format");
    attachment.creation_date = attr_string(attachment_ctx, nodes[index], "CreationDate");
    attachment.mod_date = attr_string(attachment_ctx, nodes[index], "ModDate");
    attachment.size = attr_real(attachment_ctx, nodes[index], "Size");
    attachment.visible = attr_bool(attachment_ctx, nodes[index], "Visible").value_or(true);
    if (const std::optional<std::string> usage =
            attr_string(attachment_ctx, nodes[index], "Usage")) {
      attachment.usage = *usage;
    }
    if (const pugi::xml_node file_loc = child(attachment_ctx, nodes[index], "FileLoc")) {
      attachment.file_loc = element_text(child_ctx(attachment_ctx, "FileLoc"), file_loc);
    }
    attachments.attachments.push_back(std::move(attachment));
  }
  return attachments;
}

CustomTags parse_custom_tags(const Ctx& ctx, pugi::xml_node root) {
  if (!is_root(root, "CustomTags")) {
    throw SchemaError("ofd schema: root is not an ofd:CustomTags element");
  }
  CustomTags tags;
  const std::vector<pugi::xml_node> nodes = children(ctx, root, "CustomTag");
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    const Ctx tag_ctx = child_ctx(ctx, "CustomTag", index + 1);
    CT_CustomTag tag;
    tag.namespace_uri = require_string(tag_ctx, nodes[index], "NameSpace").value_or("");
    if (const pugi::xml_node schema_loc = child(tag_ctx, nodes[index], "SchemaLoc")) {
      const std::string text = element_text(child_ctx(tag_ctx, "SchemaLoc"), schema_loc);
      if (!text.empty()) {
        tag.schema_loc = text;
      }
    }
    if (const pugi::xml_node file_loc = child(tag_ctx, nodes[index], "FileLoc")) {
      tag.file_loc = element_text(child_ctx(tag_ctx, "FileLoc"), file_loc);
    }
    tags.tags.push_back(std::move(tag));
  }
  return tags;
}

Extensions parse_extensions(const Ctx& ctx, pugi::xml_node root) {
  if (!is_root(root, "Extensions")) {
    throw SchemaError("ofd schema: root is not an ofd:Extensions element");
  }
  Extensions extensions;
  const std::vector<pugi::xml_node> nodes = children(ctx, root, "Extension");
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    const Ctx extension_ctx = child_ctx(ctx, "Extension", index + 1);
    CT_Extension extension;
    extension.app_name = require_string(extension_ctx, nodes[index], "AppName").value_or("");
    extension.company = attr_string(extension_ctx, nodes[index], "Company");
    extension.app_version = attr_string(extension_ctx, nodes[index], "AppVersion");
    extension.date = attr_string(extension_ctx, nodes[index], "Date");
    extension.ref_id = require_string(extension_ctx, nodes[index], "RefId").value_or("");
    for (pugi::xml_node node = nodes[index].first_child(); node; node = node.next_sibling()) {
      if (!is_element(node) || !xml::is_ofd_namespace(xml::ns_uri(node))) {
        continue;
      }
      const std::string_view local = xml::local_name(node);
      const Ctx node_ctx = child_ctx(extension_ctx, local);
      if (local == "Property") {
        const std::string name = require_string(node_ctx, node, "Name").value_or("");
        extension.properties.emplace_back(name, element_text(node_ctx, node));
      } else if (local == "Data") {
        // `Data` is `xs:anyType`: its text is kept, its structure is not modelled.
        extension.data = element_text(node_ctx, node);
      } else if (local == "ExtendData") {
        extension.extend_data = element_text(node_ctx, node);
      }
    }
    extensions.extensions.push_back(std::move(extension));
  }
  return extensions;
}

DocVersion parse_version(const Ctx& ctx, pugi::xml_node root) {
  if (!is_root(root, "DocVersion")) {
    throw SchemaError("ofd schema: root is not an ofd:DocVersion element");
  }
  DocVersion version;
  version.id = require_string(ctx, root, "ID").value_or("");
  version.version = attr_string(ctx, root, "Version");
  version.name = attr_string(ctx, root, "Name");
  version.creation_date = attr_string(ctx, root, "CreationDate");
  if (const pugi::xml_node list = child(ctx, root, "FileList")) {
    const Ctx list_ctx = child_ctx(ctx, "FileList");
    const std::vector<pugi::xml_node> nodes = children(list_ctx, list, "File");
    for (std::size_t index = 0; index < nodes.size(); ++index) {
      const Ctx file_ctx = child_ctx(list_ctx, "File", index + 1);
      DocVersion::FileRef file;
      file.id = require_string(file_ctx, nodes[index], "ID").value_or("");
      file.loc = element_text(file_ctx, nodes[index]);
      version.files.push_back(std::move(file));
    }
  }
  if (const pugi::xml_node doc_root = child(ctx, root, "DocRoot")) {
    version.doc_root = element_text(child_ctx(ctx, "DocRoot"), doc_root);
  }
  return version;
}

}  // namespace ofd::schema
