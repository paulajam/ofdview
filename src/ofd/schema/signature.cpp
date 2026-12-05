#include "ofd/schema/signature.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ofd::schema {
namespace {

bool is_element(const pugi::xml_node node) { return node.type() == pugi::node_element; }

// A `StampAnnot` (表 67): `Boundary` is required, `Clip` bounds the seal's drawn area.
StampAnnot read_stamp_annot(const Ctx& ctx, pugi::xml_node node) {
  StampAnnot annot;
  annot.id = attr_string(ctx, node, "ID");
  annot.page_ref = require_string(ctx, node, "PageRef").value_or("");
  annot.boundary = attr_box(ctx, node, "Boundary").value_or(BBox{});
  annot.clip = attr_box(ctx, node, "Clip");
  return annot;
}

std::optional<SignedInfo> read_signed_info(const Ctx& ctx, pugi::xml_node node) {
  SignedInfo info;
  // `Provider` is required by the schema, and several real signatures leave it out; the stamps a
  // signature declares are still readable, so its absence is a Warning and the rest is read.
  if (const pugi::xml_node provider = child(ctx, node, "Provider")) {
    const Ctx provider_ctx = child_ctx(ctx, "Provider");
    info.provider.provider_name =
        require_string(provider_ctx, provider, "ProviderName").value_or("");
    info.provider.version = attr_string(provider_ctx, provider, "Version");
    info.provider.company = attr_string(provider_ctx, provider, "Company");
  } else if (ctx.diagnostics != nullptr) {
    ctx.diagnostics->add(Diagnostic::Severity::Warning, ctx.path,
                         "SignedInfo has no Provider");
  }

  if (const pugi::xml_node method = child(ctx, node, "SignatureMethod")) {
    info.method = element_text(child_ctx(ctx, "SignatureMethod"), method);
  }
  if (const pugi::xml_node date_time = child(ctx, node, "SignatureDateTime")) {
    info.date_time = element_text(child_ctx(ctx, "SignatureDateTime"), date_time);
  }

  if (const pugi::xml_node references = child(ctx, node, "References")) {
    const Ctx references_ctx = child_ctx(ctx, "References");
    if (const std::optional<std::string> method =
            attr_string(references_ctx, references, "CheckMethod")) {
      info.check_method = *method;
    }
    const std::vector<pugi::xml_node> nodes = children(references_ctx, references, "Reference");
    for (std::size_t index = 0; index < nodes.size(); ++index) {
      const Ctx reference_ctx = child_ctx(references_ctx, "Reference", index + 1);
      SignedInfo::Reference reference;
      reference.file_ref = require_string(reference_ctx, nodes[index], "FileRef").value_or("");
      if (const pugi::xml_node check = child(reference_ctx, nodes[index], "CheckValue")) {
        reference.check_value = element_text(child_ctx(reference_ctx, "CheckValue"), check);
      }
      info.references.push_back(std::move(reference));
    }
  }

  const std::vector<pugi::xml_node> annots = children(ctx, node, "StampAnnot");
  for (std::size_t index = 0; index < annots.size(); ++index) {
    info.stamp_annots.push_back(read_stamp_annot(child_ctx(ctx, "StampAnnot", index + 1),
                                                 annots[index]));
  }
  if (const pugi::xml_node seal = child(ctx, node, "Seal")) {
    const Ctx seal_ctx = child_ctx(ctx, "Seal");
    if (const pugi::xml_node base_loc = child(seal_ctx, seal, "BaseLoc")) {
      const std::string text = element_text(child_ctx(seal_ctx, "BaseLoc"), base_loc);
      if (!text.empty()) {
        info.seal_base_loc = text;
      }
    }
  }
  return info;
}

bool is_signature_root(pugi::xml_node root) {
  return is_element(root) && xml::is_ofd_namespace(xml::ns_uri(root)) &&
         xml::local_name(root) == "Signature";
}

bool is_signatures_root(pugi::xml_node root) {
  return is_element(root) && xml::is_ofd_namespace(xml::ns_uri(root)) &&
         xml::local_name(root) == "Signatures";
}

}  // namespace

Signature parse_signature(const Ctx& ctx, pugi::xml_node root) {
  if (!is_signature_root(root)) {
    throw SchemaError("ofd schema: root is not an ofd:Signature element");
  }
  Signature signature;
  if (const pugi::xml_node signed_info = child(ctx, root, "SignedInfo")) {
    if (std::optional<SignedInfo> info = read_signed_info(child_ctx(ctx, "SignedInfo"),
                                                         signed_info)) {
      signature.signed_info = std::move(*info);
    }
  } else if (ctx.diagnostics != nullptr) {
    ctx.diagnostics->add(Diagnostic::Severity::Error, ctx.path,
                         "a Signature needs a SignedInfo");
  }
  if (const pugi::xml_node signed_value = child(ctx, root, "SignedValue")) {
    signature.signed_value = element_text(child_ctx(ctx, "SignedValue"), signed_value);
  } else if (ctx.diagnostics != nullptr) {
    ctx.diagnostics->add(Diagnostic::Severity::Error, ctx.path,
                         "a Signature needs a SignedValue");
  }
  return signature;
}

Signature parse_signature(pugi::xml_node root, Diagnostics* diagnostics) {
  if (!is_signature_root(root)) {
    throw SchemaError("ofd schema: root is not an ofd:Signature element");
  }
  Ctx ctx;
  ctx.diagnostics = diagnostics;
  ctx.path = "Signature";
  return parse_signature(ctx, root);
}

Signatures parse_signatures(const Ctx& ctx, pugi::xml_node root) {
  if (!is_signatures_root(root)) {
    throw SchemaError("ofd schema: root is not an ofd:Signatures element");
  }
  Signatures signatures;
  if (const pugi::xml_node max_sign_id = child(ctx, root, "MaxSignId")) {
    const std::string text = element_text(child_ctx(ctx, "MaxSignId"), max_sign_id);
    if (!text.empty()) {
      signatures.max_sign_id = text;
    }
  }
  const std::vector<pugi::xml_node> nodes = children(ctx, root, "Signature");
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    const Ctx entry_ctx = child_ctx(ctx, "Signature", index + 1);
    SignatureEntry entry;
    entry.id = attr_string(entry_ctx, nodes[index], "ID");
    if (const std::optional<std::string> type = attr_string(entry_ctx, nodes[index], "Type")) {
      entry.type = *type;
    }
    entry.base_loc = require_string(entry_ctx, nodes[index], "BaseLoc").value_or("");
    signatures.signatures.push_back(std::move(entry));
  }
  return signatures;
}

Signatures parse_signatures(pugi::xml_node root, Diagnostics* diagnostics) {
  if (!is_signatures_root(root)) {
    throw SchemaError("ofd schema: root is not an ofd:Signatures element");
  }
  Ctx ctx;
  ctx.diagnostics = diagnostics;
  ctx.path = "Signatures";
  return parse_signatures(ctx, root);
}

}  // namespace ofd::schema
