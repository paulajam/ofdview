#include "ofd_fixture.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ofd/inflate.hpp"

namespace ofd::test {
namespace {

// Field values pinned by the ZIP format, kept as named constants so the byte
// layout below reads like the record table.
constexpr std::uint32_t kLocalHeaderSignature = 0x04034B50;
constexpr std::uint32_t kCentralHeaderSignature = 0x02014B50;
constexpr std::uint32_t kEndOfCentralDirectorySignature = 0x06054B50;
constexpr std::uint16_t kVersionNeeded = 20;  // 2.0: stored/deflated, no ZIP64
constexpr std::uint16_t kMethodStored = 0;
constexpr std::uint16_t kFlagsNone = 0;
constexpr std::uint16_t kDosTime = 0;
constexpr std::uint16_t kDosDate = 0;

void append_u16(std::vector<std::byte>& out, std::uint16_t value) {
  out.push_back(static_cast<std::byte>(value & 0xFFu));
  out.push_back(static_cast<std::byte>(value >> 8));
}

void append_u32(std::vector<std::byte>& out, std::uint32_t value) {
  append_u16(out, static_cast<std::uint16_t>(value & 0xFFFFu));
  append_u16(out, static_cast<std::uint16_t>(value >> 16));
}

void append_bytes(std::vector<std::byte>& out, std::span<const std::byte> bytes) {
  out.insert(out.end(), bytes.begin(), bytes.end());
}

std::uint32_t to_u32(std::size_t size, const char* what) {
  if (size > std::numeric_limits<std::uint32_t>::max()) {
    throw std::length_error(std::string("test ZipWriter: ") + what + " does not fit a ZIP32 field");
  }
  return static_cast<std::uint32_t>(size);
}

}  // namespace

void ZipWriter::add(std::string name, std::string_view data) {
  if (name.empty()) {
    throw std::invalid_argument("test ZipWriter: entry name must not be empty");
  }
  const std::uint32_t local_offset = to_u32(local_headers_and_data_.size(), "archive offset");
  const std::uint32_t size = to_u32(data.size(), "entry size");
  const std::uint32_t text_offset = to_u32(name.size(), "entry name");

  const std::span<const std::byte> payload = as_bytes(data);
  append_u32(local_headers_and_data_, kLocalHeaderSignature);
  append_u16(local_headers_and_data_, kVersionNeeded);
  append_u16(local_headers_and_data_, kFlagsNone);
  append_u16(local_headers_and_data_, kMethodStored);
  append_u16(local_headers_and_data_, kDosTime);
  append_u16(local_headers_and_data_, kDosDate);
  append_u32(local_headers_and_data_, ofd::crc32(payload));
  append_u32(local_headers_and_data_, size);
  append_u32(local_headers_and_data_, size);
  append_u16(local_headers_and_data_, static_cast<std::uint16_t>(text_offset));
  append_u16(local_headers_and_data_, 0);  // extra field length
  append_bytes(local_headers_and_data_, as_bytes(name));
  append_bytes(local_headers_and_data_, payload);

  records_.push_back(Record{std::move(name), ofd::crc32(payload), size, local_offset});
}

std::vector<std::byte> ZipWriter::finish() {
  std::vector<std::byte> out = local_headers_and_data_;
  const std::uint32_t central_offset = to_u32(out.size(), "central directory offset");

  for (const Record& record : records_) {
    append_u32(out, kCentralHeaderSignature);
    append_u16(out, kVersionNeeded);  // version made by
    append_u16(out, kVersionNeeded);  // version needed
    append_u16(out, kFlagsNone);
    append_u16(out, kMethodStored);
    append_u16(out, kDosTime);
    append_u16(out, kDosDate);
    append_u32(out, record.crc32);
    append_u32(out, record.size);
    append_u32(out, record.size);
    append_u16(out, static_cast<std::uint16_t>(record.name.size()));
    append_u16(out, 0);  // extra field length
    append_u16(out, 0);  // comment length
    append_u16(out, 0);  // disk number start
    append_u16(out, 0);  // internal attributes
    append_u32(out, 0);  // external attributes
    append_u32(out, record.local_offset);
    append_bytes(out, as_bytes(record.name));
  }

  const std::uint32_t central_size = to_u32(out.size() - central_offset, "central directory size");
  const std::uint16_t count = static_cast<std::uint16_t>(records_.size());
  append_u32(out, kEndOfCentralDirectorySignature);
  append_u16(out, 0);  // this disk number
  append_u16(out, 0);  // disk with the central directory
  append_u16(out, count);
  append_u16(out, count);
  append_u32(out, central_size);
  append_u32(out, central_offset);
  append_u16(out, 0);  // archive comment length
  return out;
}

namespace {

// Page sizes are written as the shortest decimal that round-trips, so the package
// layer reads back exactly the value the test passed in.
std::string format_real(float value) {
  char buffer[32];
  std::snprintf(buffer, sizeof buffer, "%g", static_cast<double>(value));
  return buffer;
}

constexpr std::string_view kOfdNsDeclaration = "xmlns:ofd=\"http://www.ofdspec.org/2016\"";
constexpr std::string_view kXmlDeclaration = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";

}  // namespace

std::vector<std::byte> make_minimal_ofd(int page_count, float w_mm, float h_mm) {
  if (page_count < 0) {
    throw std::invalid_argument("test make_minimal_ofd: page_count must not be negative");
  }
  const std::string box = "0 0 " + format_real(w_mm) + " " + format_real(h_mm);

  ZipWriter writer;
  writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " +
                             std::string(kOfdNsDeclaration) +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody><ofd:DocInfo>"
                             "<ofd:DocID>minimal</ofd:DocID></ofd:DocInfo>"
                             "<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot>"
                             "</ofd:DocBody></ofd:OFD>");

  std::string document = std::string(kXmlDeclaration) + "<ofd:Document " +
                         std::string(kOfdNsDeclaration) +
                         "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>" + box +
                         "</ofd:PhysicalBox></ofd:PageArea></ofd:CommonData><ofd:Pages>";
  for (int page = 0; page < page_count; ++page) {
    document += "<ofd:Page ID=\"" + std::to_string(page + 1) + "\" BaseLoc=\"Pages/Page_" +
                std::to_string(page) + "/Content.xml\"/>";
  }
  document += "</ofd:Pages></ofd:Document>";
  writer.add("Doc_0/Document.xml", document);

  for (int page = 0; page < page_count; ++page) {
    writer.add("Doc_0/Pages/Page_" + std::to_string(page) + "/Content.xml",
               std::string(kXmlDeclaration) + "<ofd:Page " +
                   std::string(kOfdNsDeclaration) +
                   "><ofd:Area><ofd:PhysicalBox>" + box +
                   "</ofd:PhysicalBox></ofd:Area><ofd:Content/></ofd:Page>");
  }
  return writer.finish();
}

std::string ofd_res_xml(std::string_view children) {
  return std::string(kXmlDeclaration) + "<ofd:Res " + std::string(kOfdNsDeclaration) + ">" +
         std::string(children) + "</ofd:Res>";
}

pugi::xml_node parse_res_root(pugi::xml_document& doc, std::string_view children) {
  const std::string text = ofd_res_xml(children);
  if (!ofd::xml::load(doc, as_bytes(text), nullptr)) {
    return pugi::xml_node();
  }
  return ofd::xml::child(doc, ofd::xml::kOfdNs, "Res");
}

pugi::xml_node parse_page_root(pugi::xml_document& doc, std::string_view children, float w_mm,
                               float h_mm) {
  const std::string text =
      std::string(kXmlDeclaration) + "<ofd:Page " + std::string(kOfdNsDeclaration) +
      "><ofd:Area><ofd:PhysicalBox>0 0 " + format_real(w_mm) + " " + format_real(h_mm) +
      "</ofd:PhysicalBox></ofd:Area><ofd:Content>" + std::string(children) +
      "</ofd:Content></ofd:Page>";
  if (!ofd::xml::load(doc, as_bytes(text), nullptr)) {
    return pugi::xml_node();
  }
  return ofd::xml::child(doc, ofd::xml::kOfdNs, "Page");
}

namespace {

// One CommonData resource reference: "Res/PublicRes.xml" becomes
// `<ofd:PublicRes BaseLoc="Res">PublicRes.xml</ofd:PublicRes>`, and an entry sitting
// directly in the document directory gets no BaseLoc.
std::string res_reference(std::string_view element, std::string_view entry) {
  if (entry.empty()) {
    return std::string();
  }
  const std::size_t slash = entry.rfind('/');
  std::string reference = "<ofd:" + std::string(element);
  if (slash != std::string_view::npos) {
    reference += " BaseLoc=\"" + std::string(entry.substr(0, slash)) + "\"";
  }
  const std::size_t name_offset = slash == std::string_view::npos ? 0 : slash + 1;
  reference += ">" + std::string(entry.substr(name_offset)) + "</ofd:" + std::string(element) +
               ">";
  return reference;
}

}  // namespace

std::vector<std::byte> make_resource_ofd(
    std::string_view public_res, std::string_view document_res,
    std::initializer_list<std::pair<std::string, std::string>> files) {
  return make_resource_ofd_at("Doc_0/Document.xml", public_res, document_res, files);
}

std::vector<std::byte> make_resource_ofd_at(
    std::string_view document_entry, std::string_view public_res,
    std::string_view document_res,
    std::initializer_list<std::pair<std::string, std::string>> files) {
  ZipWriter writer;
  writer.add("OFD.xml", std::string(kXmlDeclaration) + "<ofd:OFD " +
                             std::string(kOfdNsDeclaration) +
                             " DocType=\"OFD\" Version=\"1.0\"><ofd:DocBody>"
                             "<ofd:DocRoot>" +
                             std::string(document_entry) +
                             "</ofd:DocRoot></ofd:DocBody></ofd:OFD>");

  writer.add(std::string(document_entry),
             std::string(kXmlDeclaration) + "<ofd:Document " +
                 std::string(kOfdNsDeclaration) +
                 "><ofd:CommonData><ofd:PageArea><ofd:PhysicalBox>0 0 210 297"
                 "</ofd:PhysicalBox></ofd:PageArea>" +
                 res_reference("PublicRes", public_res) +
                 res_reference("DocumentRes", document_res) +
                 "</ofd:CommonData><ofd:Pages>"
                 "<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
                 "</ofd:Pages></ofd:Document>");

  // The page content sits under the document's own directory, exactly like a resource.
  const std::size_t slash = document_entry.rfind('/');
  const std::string doc_dir = slash == std::string_view::npos
                                  ? std::string()
                                  : std::string(document_entry.substr(0, slash + 1));
  writer.add(doc_dir + "Pages/Page_0/Content.xml", std::string(kXmlDeclaration) +
                                                       "<ofd:Page " +
                                                       std::string(kOfdNsDeclaration) + "/>");

  for (const std::pair<std::string, std::string>& file : files) {
    writer.add(file.first, file.second);
  }
  return writer.finish();
}

}  // namespace ofd::test
