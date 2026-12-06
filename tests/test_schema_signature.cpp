#include <optional>
#include <string>
#include <string_view>

#include "ofd/schema/signature.hpp"
#include "ofd/xml.hpp"
#include "ofd_fixture.hpp"
#include "test_framework.hpp"

namespace {

struct Fixture {
  pugi::xml_document doc;
  ofd::schema::Diagnostics diagnostics;
  ofd::schema::Ctx ctx{ofd::xml::kOfdNs, &diagnostics, "Signature"};
  pugi::xml_node node;

  explicit Fixture(std::string_view xml, std::string_view path = "Signature") {
    ctx.path = std::string(path);
    ofd::xml::load(doc, ofd::test::as_bytes(xml), nullptr);
    node = doc.first_child();
  }
};

constexpr std::string_view kNs = "xmlns:ofd=\"http://www.ofdspec.org/2016\"";

}  // namespace

TEST(schema_signature_parses_signed_info_stamps_and_seal) {
  Fixture f(std::string("<ofd:Signature ") + std::string(kNs) + "><ofd:SignedInfo>"
            "<ofd:Provider ProviderName=\"iOFD\" Version=\"1.0\" Company=\"Example\"/>"
            "<ofd:SignatureMethod>SM3</ofd:SignatureMethod>"
            "<ofd:SignatureDateTime>2024-01-02</ofd:SignatureDateTime>"
            "<ofd:References CheckMethod=\"SHA1\">"
            "<ofd:Reference FileRef=\"/Doc_0/Document.xml\">"
            "<ofd:CheckValue>abc=</ofd:CheckValue></ofd:Reference>"
            "</ofd:References>"
            "<ofd:StampAnnot ID=\"1\" PageRef=\"7\" Boundary=\"10 20 30 20\"/>"
            "<ofd:StampAnnot ID=\"2\" PageRef=\"7\" Boundary=\"0 0 5 5\" Clip=\"1 1 3 3\"/>"
            "<ofd:Seal><ofd:BaseLoc>Seal.esl</ofd:BaseLoc></ofd:Seal>"
            "</ofd:SignedInfo><ofd:SignedValue>SignedValue.dat</ofd:SignedValue>"
            "</ofd:Signature>");
  const ofd::schema::Signature signature = ofd::schema::parse_signature(f.ctx, f.node);
  const ofd::schema::SignedInfo& info = signature.signed_info;
  CHECK_EQ(info.provider.provider_name, std::string("iOFD"));
  REQUIRE(info.provider.version.has_value());
  CHECK_EQ(*info.provider.version, std::string("1.0"));
  REQUIRE(info.method.has_value());
  CHECK_EQ(*info.method, std::string("SM3"));
  REQUIRE(info.date_time.has_value());
  CHECK_EQ(*info.date_time, std::string("2024-01-02"));
  CHECK_EQ(info.check_method, std::string("SHA1"));
  REQUIRE(info.references.size() == 1u);
  CHECK_EQ(info.references[0].file_ref, std::string("/Doc_0/Document.xml"));
  CHECK_EQ(info.references[0].check_value, std::string("abc="));
  REQUIRE(info.stamp_annots.size() == 2u);
  CHECK_EQ(info.stamp_annots[0].page_ref, std::string("7"));
  CHECK_EQ(info.stamp_annots[0].boundary.x, 10.0f);
  CHECK_EQ(info.stamp_annots[0].boundary.h, 20.0f);
  REQUIRE(info.stamp_annots[1].clip.has_value());
  CHECK_EQ(info.stamp_annots[1].clip->w, 3.0f);
  REQUIRE(info.seal_base_loc.has_value());
  CHECK_EQ(*info.seal_base_loc, std::string("Seal.esl"));
  CHECK_EQ(signature.signed_value, std::string("SignedValue.dat"));
  CHECK(f.diagnostics.empty());
}

TEST(schema_signature_keeps_the_default_check_method) {
  Fixture f(std::string("<ofd:Signature ") + std::string(kNs) + "><ofd:SignedInfo>"
            "<ofd:Provider ProviderName=\"P\"/><ofd:References>"
            "<ofd:Reference FileRef=\"f\"><ofd:CheckValue>v</ofd:CheckValue></ofd:Reference>"
            "</ofd:References></ofd:SignedInfo><ofd:SignedValue>s</ofd:SignedValue>"
            "</ofd:Signature>");
  const ofd::schema::Signature signature = ofd::schema::parse_signature(f.ctx, f.node);
  CHECK_EQ(signature.signed_info.check_method, std::string("MD5"));
}

TEST(schema_signatures_parses_entries_and_type) {
  Fixture f(std::string("<ofd:Signatures ") + std::string(kNs) +
            "><ofd:MaxSignId>10</ofd:MaxSignId>"
            "<ofd:Signature ID=\"1\" BaseLoc=\"Sign_0/Signature.xml\"/>"
            "<ofd:Signature ID=\"2\" Type=\"Sign\" BaseLoc=\"Sign_1/Signature.xml\"/>"
            "</ofd:Signatures>",
            "Signatures");
  const ofd::schema::Signatures signatures = ofd::schema::parse_signatures(f.ctx, f.node);
  REQUIRE(signatures.max_sign_id.has_value());
  CHECK_EQ(*signatures.max_sign_id, std::string("10"));
  REQUIRE(signatures.signatures.size() == 2u);
  CHECK_EQ(signatures.signatures[0].type, std::string("Seal"));
  CHECK_EQ(signatures.signatures[1].type, std::string("Sign"));
  REQUIRE(signatures.signatures[1].id.has_value());
  CHECK_EQ(*signatures.signatures[1].id, std::string("2"));
  CHECK_EQ(signatures.signatures[1].base_loc, std::string("Sign_1/Signature.xml"));
}

TEST(schema_signature_rejects_wrong_root) {
  Fixture f(std::string("<ofd:Signatures ") + std::string(kNs) + "/>");
  CHECK(ofd::test::throws<ofd::schema::SchemaError>(
      [&] { (void)ofd::schema::parse_signature(f.ctx, f.node); }));
}

TEST(schema_signature_reports_an_absent_stamp_boundary) {
  // Signature.xsd marks `StampAnnot@Boundary` required: it is where the seal is drawn, and a
  // stamp without one has no place on the page. The missing attribute is an Error, not a silently
  // empty box.
  Fixture f(std::string("<ofd:Signature ") + std::string(kNs) + "><ofd:SignedInfo>"
            "<ofd:Provider ProviderName=\"iOFD\"/>"
            "<ofd:StampAnnot ID=\"1\" PageRef=\"7\"/>"
            "</ofd:SignedInfo><ofd:SignedValue>SignedValue.dat</ofd:SignedValue></ofd:Signature>");
  const ofd::schema::Signature signature = ofd::schema::parse_signature(f.ctx, f.node);
  REQUIRE(f.diagnostics.count(ofd::schema::Diagnostic::Severity::Error) == 1u);
  CHECK(f.diagnostics.entries().front().path.find("Boundary") != std::string::npos);
  REQUIRE(signature.signed_info.stamp_annots.size() == 1u);
  CHECK_EQ(signature.signed_info.stamp_annots[0].boundary.w, 0.0f);
}
