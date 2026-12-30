// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/xmp_patch_internal.h"
#include "../src/openmeta/xmp_projection_internal.h"
#include "openmeta/meta_key.h"
#include "openmeta/meta_store.h"
#include "openmeta/meta_value.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/xmp_decode.h"
#include "openmeta/xmp_dump.h"
#include "openmeta/xmp_structure.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    static constexpr std::string_view kRootNs = "urn:test:custom:root";
    static constexpr std::string_view kIptc4xmpExtNs
        = "http://iptc.org/std/Iptc4xmpExt/2008-02-29/";

    static void add_container(MetaStore* store, BlockId block,
                              std::string_view schema_ns, std::string_view path,
                              XmpContainerKind kind)
    {
        const MetadataAuthoringEntry request
            = make_xmp_container_entry(schema_ns, path, kind);
        Entry entry;
        entry.key = make_xmp_property_key(store->arena(), schema_ns, path);
        entry.origin.block      = block;
        entry.origin.wire_type  = request.wire_type;
        entry.origin.wire_count = request.wire_count;
        (void)store->add_entry(entry);
    }

    static EntryId add_text(MetaStore* store, BlockId block,
                            std::string_view schema_ns, std::string_view path,
                            std::string_view text,
                            EntryFlags flags = EntryFlags::None)
    {
        Entry entry;
        entry.key   = make_xmp_property_key(store->arena(), schema_ns, path);
        entry.value = make_text(store->arena(), text, TextEncoding::Utf8);
        entry.origin.block      = block;
        entry.origin.wire_type  = WireType { WireFamily::Other, 0U };
        entry.origin.wire_count = static_cast<uint32_t>(text.size());
        entry.flags             = flags;
        return store->add_entry(entry);
    }

    static MetaStore make_tree_store()
    {
        MetaStore store;
        const BlockId block = store.add_block(BlockInfo {});
        add_container(&store, block, kRootNs, "Record",
                      XmpContainerKind::Struct);
        add_container(&store, block, kRootNs, "Record/Items",
                      XmpContainerKind::Seq);
        add_container(&store, block, kRootNs, "Record/Items[1]",
                      XmpContainerKind::LangAlt);
        add_text(&store, block, kRootNs, "Record/Items[1][@xml:lang=en-US]",
                 "English item");
        add_text(&store, block, kRootNs, "Record/Items[1][@xml:lang=x-default]",
                 "Default item");
        add_container(&store, block, kRootNs, "Record/Bag",
                      XmpContainerKind::Bag);
        add_text(&store, block, kRootNs, "Record/Bag[1]", "bag item");
        add_container(&store, block, kRootNs, "Record/Empty",
                      XmpContainerKind::Seq);
        add_text(
            &store, block, kRootNs,
            "Record/nsu_75726e3a746573743a637573746f6d3a6e657374266564:Value",
            "  A & < > Ω\r\t\nB  ");
        store.finalize();
        return store;
    }

    static std::vector<std::byte> render_custom_tree(const MetaStore& store)
    {
        XmpPortableOptions options;
        options.include_existing_xmp = true;
        options.existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        const XmpDumpResult measured = dump_xmp_portable(store, {}, options);
        if (measured.status != XmpDumpStatus::OutputTruncated)
            return {};
        std::vector<std::byte> output(static_cast<size_t>(measured.needed));
        const XmpDumpResult written = dump_xmp_portable(store, output, options);
        if (written.status != XmpDumpStatus::Ok)
            return {};
        output.resize(static_cast<size_t>(written.written));
        return output;
    }

    static std::string_view as_string(std::span<const std::byte> bytes) noexcept
    {
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static std::string_view arena_string(const ByteArena& arena,
                                         ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static std::vector<std::string> tree_signature(const MetaStore& store)
    {
        std::vector<std::string> signature;
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty
                || any(entry.flags, EntryFlags::Deleted)) {
                continue;
            }
            const std::string_view path
                = arena_string(store.arena(),
                               entry.key.data.xmp_property.property_path);
            const std::string_view schema
                = arena_string(store.arena(),
                               entry.key.data.xmp_property.schema_ns);
            // The writer adds its toolkit attribute outside the custom data.
            if (schema == "adobe:ns:meta/" && path == "XMPToolkit")
                continue;
            std::string item(schema);
            item.push_back('|');
            item.append(path);
            item.push_back('|');
            const XmpContainerKind kind = xmp_container_kind(entry);
            if (kind != XmpContainerKind::None) {
                item.push_back('D');
                item.push_back(
                    static_cast<char>('0' + static_cast<uint8_t>(kind)));
            } else if (entry.value.kind == MetaValueKind::Text) {
                item.push_back('T');
                const std::span<const std::byte> raw = store.arena().span(
                    entry.value.data.span);
                item.append(reinterpret_cast<const char*>(raw.data()),
                            raw.size());
            } else {
                item.push_back('E');
            }
            signature.push_back(std::move(item));
        }
        std::sort(signature.begin(), signature.end());
        return signature;
    }

    static bool has_text_at(const MetaStore& store, std::string_view path,
                            std::string_view expected,
                            std::string_view schema = kRootNs) noexcept
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty
                || xmp_container_kind(entry) != XmpContainerKind::None
                || entry.value.kind != MetaValueKind::Text
                || arena_string(store.arena(),
                                entry.key.data.xmp_property.schema_ns)
                       != schema
                || arena_string(store.arena(),
                                entry.key.data.xmp_property.property_path)
                       != path) {
                continue;
            }
            const std::span<const std::byte> raw = store.arena().span(
                entry.value.data.span);
            if (as_string(raw) == expected)
                return true;
        }
        return false;
    }

    static XmpDecodeStatus decode_custom_status(std::string_view packet,
                                                XmpDecodeOptions options)
    {
        MetaStore store;
        options.preserve_custom_structures = true;
        const std::span<const std::byte> bytes(
            reinterpret_cast<const std::byte*>(packet.data()), packet.size());
        return decode_xmp_packet(bytes, store, EntryFlags::None, options).status;
    }

    static std::span<const std::byte> custom_packet() noexcept
    {
        static constexpr std::string_view kPacket
            = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
              "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
              "xmlns:xml='http://www.w3.org/XML/1998/namespace' "
              "xmlns:m='urn:test:custom:root' "
              "xmlns:n='urn:test:custom:nest&amp;ed'>"
              "<rdf:RDF><rdf:Description>"
              "<m:Record rdf:parseType='Resource'>"
              "<m:Items><rdf:Seq><rdf:li><rdf:Alt>"
              "<rdf:li xml:lang='en-US'>  item &amp; &lt;Ω&#13;\n  </rdf:li>"
              "<rdf:li xml:lang='x-default'>default</rdf:li>"
              "</rdf:Alt></rdf:li><rdf:li><rdf:Alt>"
              "<rdf:li xml:lang='x-default'>second item</rdf:li>"
              "</rdf:Alt></rdf:li></rdf:Seq></m:Items>"
              "<m:Bag><rdf:Bag><rdf:li>one</rdf:li>"
              "<rdf:li>two</rdf:li></rdf:Bag></m:Bag>"
              "<m:Empty><rdf:Seq/></m:Empty>"
              "<n:Value>  A &amp; &lt; &gt; Ω&#13;\t\nB  </n:Value>"
              "</m:Record></rdf:Description></rdf:RDF></x:xmpmeta>";
        return std::span<const std::byte>(reinterpret_cast<const std::byte*>(
                                              kPacket.data()),
                                          kPacket.size());
    }

    static std::string make_region_list_packet(std::string_view container,
                                               uint32_t region_count)
    {
        std::string packet
            = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
              "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
              "xmlns:mwg-rs='http://www.metadataworkinggroup.com/schemas/regions/' "
              "xmlns:stArea='http://ns.adobe.com/xmp/sType/Area#' "
              "xmlns:stDim='http://ns.adobe.com/xap/1.0/sType/Dimensions#' "
              "xmlns:test='urn:example:safe'><rdf:RDF><rdf:Description>"
              "<mwg-rs:Regions rdf:parseType='Resource'>"
              "<mwg-rs:AppliedToDimensions stDim:w='3' stDim:h='4' "
              "stDim:unit='unit'/>"
              "<mwg-rs:RegionList><rdf:";
        packet.append(container);
        packet.append("><rdf:li><rdf:Description mwg-rs:Type='Sample'>"
                      "<mwg-rs:Area stArea:y='1' stArea:x='2' "
                      "stArea:unit='unit'/>"
                      "<mwg-rs:Extensions test:ConfidenceLevel='3'/>"
                      "</rdf:Description></rdf:li>");
        for (uint32_t index = 1U; index < region_count; ++index) {
            packet.append("<rdf:li><rdf:Description mwg-rs:Type='Sample'>"
                          "<mwg-rs:Area stArea:y='1' stArea:x='2' "
                          "stArea:unit='unit'/>"
                          "<mwg-rs:Extensions test:ConfidenceLevel='3'/>"
                          "</rdf:Description></rdf:li>");
        }
        packet.append("</rdf:");
        packet.append(container);
        packet.append("></mwg-rs:RegionList>"
                      "</mwg-rs:Regions></rdf:Description></rdf:RDF>"
                      "</x:xmpmeta>");
        return packet;
    }

    static std::string make_qualified_profile_packet(bool nested_root,
                                                     uint32_t camera_count)
    {
        std::string packet
            = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
              "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
              "xmlns:device='http://ns.google.com/photos/dd/1.0/device/' "
              "xmlns:profile='http://ns.google.com/photos/dd/1.0/profile/' "
              "xmlns:test='urn:example:safe'><rdf:RDF><rdf:Description>";
        if (nested_root)
            packet.append("<device:Group rdf:parseType='Resource'>");
        packet.append("<device:Profiles><rdf:Seq><rdf:li "
                      "rdf:parseType='Resource'><rdf:value "
                      "rdf:parseType='Resource'><profile:Type>Sample"
                      "</profile:Type><profile:CameraIndices><rdf:Seq>");
        for (uint32_t index = 0U; index < camera_count; ++index) {
            packet.append("<rdf:li>");
            packet.append(std::to_string(index));
            packet.append("</rdf:li>");
        }
        packet.append("</rdf:Seq></profile:CameraIndices></rdf:value>"
                      "<rdf:type>test:DeviceProfile</rdf:type>"
                      "</rdf:li></rdf:Seq></device:Profiles>");
        if (nested_root)
            packet.append("</device:Group>");
        packet.append("</rdf:Description></rdf:RDF></x:xmpmeta>");
        return packet;
    }

}  // namespace

TEST(XmpStructureIo, EmitsDeclaredContainersAndExactCustomText)
{
    MetaStore store = make_tree_store();
    XmpPortableOptions options;
    options.include_existing_xmp = true;
    options.existing_namespace_policy
        = XmpExistingNamespacePolicy::PreserveCustom;
    const XmpDumpResult measured = dump_xmp_portable(store, {}, options);
    ASSERT_EQ(measured.status, XmpDumpStatus::OutputTruncated);
    std::vector<std::byte> output(static_cast<size_t>(measured.needed));
    const XmpDumpResult emitted = dump_xmp_portable(store, output, options);
    ASSERT_EQ(emitted.status, XmpDumpStatus::Ok);
    const std::string_view xml = as_string(
        std::span<const std::byte>(output.data(),
                                   static_cast<size_t>(emitted.written)));
    EXPECT_NE(xml.find("<rdf:Bag>"), std::string_view::npos);
    EXPECT_NE(xml.find("<rdf:Seq>"), std::string_view::npos);
    EXPECT_NE(xml.find("<rdf:Alt>"), std::string_view::npos);
    const size_t default_language = xml.find("xml:lang=\"x-default\"");
    const size_t english_language = xml.find("xml:lang=\"en-US\"");
    EXPECT_NE(default_language, std::string_view::npos);
    EXPECT_NE(english_language, std::string_view::npos);
    EXPECT_LT(default_language, english_language);
    EXPECT_NE(xml.find("xmlns:omns1=\"urn:test:custom:nest&amp;ed\""),
              std::string_view::npos);
    EXPECT_NE(xml.find("xmlns:omns2=\"urn:test:custom:root\""),
              std::string_view::npos);
    EXPECT_NE(xml.find("&amp; &lt; &gt; Ω&#13;\t\nB  "),
              std::string_view::npos);
    EXPECT_NE(xml.find("<omns1:Value>"), std::string_view::npos);
    EXPECT_EQ(xml.find("<omns2:Record>"), std::string_view::npos);
    EXPECT_NE(xml.find("<omns2:Record rdf:parseType=\"Resource\">"),
              std::string_view::npos);
}

TEST(XmpStructureIo, MarkerOnlyCustomRootGetsADeclaredPrefix)
{
    static constexpr std::string_view kMarkerNs = "urn:test:marker-only";
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    add_container(&store, block, kMarkerNs, "EmptyArray",
                  XmpContainerKind::Bag);
    store.finalize();

    XmpPortableOptions options;
    options.include_existing_xmp = true;
    options.existing_namespace_policy
        = XmpExistingNamespacePolicy::PreserveCustom;
    const XmpDumpResult measured = dump_xmp_portable(store, {}, options);
    ASSERT_EQ(measured.status, XmpDumpStatus::OutputTruncated);
    std::vector<std::byte> output(static_cast<size_t>(measured.needed));
    const XmpDumpResult emitted = dump_xmp_portable(store, output, options);
    ASSERT_EQ(emitted.status, XmpDumpStatus::Ok);
    const std::string_view xml = as_string(
        std::span<const std::byte>(output.data(),
                                   static_cast<size_t>(emitted.written)));
    EXPECT_NE(xml.find("xmlns:omns1=\"urn:test:marker-only\""),
              std::string_view::npos);
    EXPECT_NE(xml.find("<omns1:EmptyArray>"), std::string_view::npos);
    EXPECT_NE(xml.find("<rdf:Bag>"), std::string_view::npos);
}

TEST(XmpStructureIo, DeletedOnlyCustomNamespaceDoesNotLeakIntoPacket)
{
    static constexpr std::string_view kDeletedNs = "urn:aaa:deleted-only";
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    add_container(&store, block, kRootNs, "Record", XmpContainerKind::Struct);
    add_text(&store, block, kRootNs, "Record/Value", "live");
    add_text(&store, block, kDeletedNs, "Gone", "deleted", EntryFlags::Deleted);
    store.finalize();

    const std::vector<std::byte> packet = render_custom_tree(store);
    ASSERT_FALSE(packet.empty());
    const std::string_view xml = as_string(
        std::span<const std::byte>(packet.data(), packet.size()));
    EXPECT_EQ(xml.find(kDeletedNs), std::string_view::npos);
    EXPECT_NE(xml.find("xmlns:omns1=\"urn:test:custom:root\""),
              std::string_view::npos);
    EXPECT_EQ(xml.find("xmlns:omns2="), std::string_view::npos);
}

TEST(XmpStructureIo, InvalidGraphAndOptionsLeaveCallerOutputUntouched)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    add_container(&store, block, kRootNs, "Record", XmpContainerKind::Struct);
    add_text(&store, block, kRootNs, "Record/Missing/Value", "orphan");
    store.finalize();

    std::array<std::byte, 128U> output;
    output.fill(std::byte { 0x5a });
    const std::array<std::byte, 128U> initial = output;
    XmpPortableOptions options;
    options.include_existing_xmp = true;
    options.existing_namespace_policy
        = XmpExistingNamespacePolicy::PreserveCustom;
    const XmpDumpResult invalid = dump_xmp_portable(store, output, options);
    EXPECT_EQ(invalid.status, XmpDumpStatus::InvalidMetadata);
    EXPECT_EQ(output, initial);

    std::array<std::byte, 4096U> excluded_output;
    excluded_output.fill(std::byte { 0x2a });
    XmpPortableOptions excluded      = options;
    excluded.include_existing_xmp    = false;
    const XmpDumpResult not_selected = dump_xmp_portable(store, excluded_output,
                                                         excluded);
    EXPECT_EQ(not_selected.status, XmpDumpStatus::Ok);
    const std::string_view excluded_xml = as_string(
        std::span<const std::byte>(excluded_output.data(),
                                   static_cast<size_t>(not_selected.written)));
    EXPECT_EQ(excluded_xml.find("Record"), std::string_view::npos);
    EXPECT_EQ(excluded_xml.find("Missing"), std::string_view::npos);
    EXPECT_EQ(excluded_xml.find(kRootNs), std::string_view::npos);
    EXPECT_EQ(excluded_xml.find("xmlns:omns"), std::string_view::npos);

    excluded = options;
    excluded.existing_namespace_policy
        = XmpExistingNamespacePolicy::KnownPortableOnly;
    const XmpDumpResult known_only = dump_xmp_portable(store, excluded_output,
                                                       excluded);
    EXPECT_EQ(known_only.status, XmpDumpStatus::Ok);
    const std::string_view known_only_xml = as_string(
        std::span<const std::byte>(excluded_output.data(),
                                   static_cast<size_t>(known_only.written)));
    EXPECT_EQ(known_only_xml.find("Record"), std::string_view::npos);
    EXPECT_EQ(known_only_xml.find("Missing"), std::string_view::npos);
    EXPECT_EQ(known_only_xml.find(kRootNs), std::string_view::npos);
    EXPECT_EQ(known_only_xml.find("xmlns:omns"), std::string_view::npos);

    std::vector<std::byte> sidecar(32U, std::byte { 0x3c });
    XmpSidecarOptions sidecar_options;
    sidecar_options.format              = XmpSidecarFormat::Portable;
    sidecar_options.portable            = options;
    const XmpDumpResult invalid_sidecar = dump_xmp_sidecar(store, &sidecar,
                                                           sidecar_options);
    EXPECT_EQ(invalid_sidecar.status, XmpDumpStatus::InvalidMetadata);
    EXPECT_EQ(sidecar, std::vector<std::byte>(32U, std::byte { 0x3c }));

    MetaStore valid              = make_tree_store();
    options.structures.max_nodes = 0U;
    output.fill(std::byte { 0x6b });
    const std::array<std::byte, 128U> invalid_options_initial = output;
    const XmpDumpResult invalid_options = dump_xmp_portable(valid, output,
                                                            options);
    EXPECT_EQ(invalid_options.status, XmpDumpStatus::InvalidOptions);
    EXPECT_EQ(output, invalid_options_initial);

    XmpSidecarRequest request;
    request.format                        = XmpSidecarFormat::Portable;
    request.portable_structures.max_nodes = 0U;
    EXPECT_EQ(make_xmp_sidecar_options(request).portable.structures.max_nodes,
              0U);
    sidecar.assign(24U, std::byte { 0x4d });
    const std::vector<std::byte> request_initial = sidecar;
    const XmpDumpResult request_invalid = dump_xmp_sidecar(valid, &sidecar,
                                                           request);
    EXPECT_EQ(request_invalid.status, XmpDumpStatus::InvalidOptions);
    EXPECT_EQ(sidecar, request_initial);
}

TEST(XmpStructureIo, RejectsOutputAliasAndRetainsShortSpanPrefix)
{
    MetaStore store = make_tree_store();
    XmpPortableOptions options;
    options.include_existing_xmp = true;
    options.existing_namespace_policy
        = XmpExistingNamespacePolicy::PreserveCustom;

    std::span<std::byte> arena_output = store.arena().bytes_mut();
    std::vector<std::byte> arena_before(arena_output.begin(),
                                        arena_output.end());
    const XmpDumpResult overlap = dump_xmp_portable(store, arena_output,
                                                    options);
    EXPECT_EQ(overlap.status, XmpDumpStatus::InvalidOptions);
    EXPECT_TRUE(std::equal(arena_output.begin(), arena_output.end(),
                           arena_before.begin(), arena_before.end()));

    const std::vector<std::byte> complete = render_custom_tree(store);
    ASSERT_FALSE(complete.empty());
    std::array<std::byte, 37U> short_output;
    short_output.fill(std::byte { 0 });
    const XmpDumpResult short_result = dump_xmp_portable(store, short_output,
                                                         options);
    EXPECT_EQ(short_result.status, XmpDumpStatus::OutputTruncated);
    EXPECT_EQ(short_result.written, short_output.size());
    EXPECT_TRUE(std::equal(short_output.begin(), short_output.end(),
                           complete.begin(),
                           complete.begin() + short_output.size()));
}

TEST(XmpStructureIo, PortableOutputCoalescesOnlyCompleteDecodedPackets)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for XMP packet readback.";
#endif
    static constexpr std::string_view standard
        = "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
          "<rdf:Description xmlns:dc='http://purl.org/dc/elements/1.1/'>"
          "<dc:subject><rdf:Bag><rdf:li>blue</rdf:li><rdf:li>blue</rdf:li>"
          "</rdf:Bag></dc:subject></rdf:Description></rdf:RDF>";
    XmpDecodeOptions decode;
    decode.preserve_custom_structures = true;
    for (const auto packet :
         { custom_packet(), std::as_bytes(std::span(standard)) }) {
        MetaStore once, twice;
        ASSERT_EQ(
            decode_xmp_packet(packet, once, EntryFlags::None, decode).status,
            XmpDecodeStatus::Ok);
        once.finalize();
        for (unsigned n = 0; n < 2U; ++n)
            ASSERT_EQ(decode_xmp_packet(packet, twice, EntryFlags::None, decode)
                          .status,
                      XmpDecodeStatus::Ok);
        twice.finalize();
        const auto reference = render_custom_tree(once);
        ASSERT_FALSE(reference.empty());
        EXPECT_EQ(render_custom_tree(twice), reference);
        EXPECT_EQ(twice.entries().size(), 2U * once.entries().size());
        PrepareTransferRequest request;
        request.xmp_include_existing = true;
        request.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        PreparedTransferBundle bundle;
        const auto prepared = prepare_metadata_for_target(twice, request,
                                                          &bundle);
        ASSERT_EQ(prepared.status, TransferStatus::Ok) << prepared.message;
        ASSERT_FALSE(bundle.generated_xmp_sidecar.empty());
        PreparedTransferBundle single;
        ASSERT_EQ(prepare_metadata_for_target(once, request, &single).status,
                  TransferStatus::Ok);
        EXPECT_EQ(bundle.generated_xmp_sidecar, single.generated_xmp_sidecar);
        EXPECT_EQ(twice.entries().size(), 2U * once.entries().size());
    }
    // A retained declaration needs one node even if the raw store has two.
    const std::string_view empty
        = "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
          "<rdf:Description xmlns:t='urn:test'><t:List><rdf:Bag/></t:List>"
          "</rdf:Description></rdf:RDF>";
    MetaStore repeated;
    for (unsigned i = 0U; i < 2U; ++i)
        ASSERT_EQ(decode_xmp_packet(std::as_bytes(std::span(empty)), repeated,
                                    EntryFlags::None, decode)
                      .status,
                  XmpDecodeStatus::Ok);
    repeated.finalize();
    ASSERT_EQ(repeated.entries().size(), 2U);
    PrepareTransferRequest bounded;
    bounded.xmp_include_existing = true;
    bounded.xmp_existing_namespace_policy
        = XmpExistingNamespacePolicy::PreserveCustom;
    bounded.xmp_structures.max_nodes         = 1U;
    bounded.xmp_structures.max_request_bytes = 12U;  // urn:test + List
    PreparedTransferBundle output;
    EXPECT_EQ(prepare_metadata_for_target(repeated, bounded, &output).status,
              TransferStatus::Ok);
    bounded.xmp_structures.max_request_bytes = 11U;
    EXPECT_EQ(prepare_metadata_for_target(repeated, bounded, &output).status,
              TransferStatus::LimitExceeded);

    // Equal path counts and a shared first value are insufficient.
    std::string changed(standard);
    changed.replace(changed.rfind("blue"), 4U, "rose");
    MetaStore mixed;
    ASSERT_EQ(
        decode_xmp_packet(std::as_bytes(std::span(standard)), mixed).status,
        XmpDecodeStatus::Ok);
    ASSERT_EQ(decode_xmp_packet(std::as_bytes(std::span(changed)), mixed).status,
              XmpDecodeStatus::Ok);
    mixed.finalize();
    const auto packet = render_custom_tree(mixed);
    EXPECT_NE(as_string(packet).find(">rose</rdf:li>"), std::string_view::npos);
}

TEST(XmpStructureIo, OptInDecodeRetainsTreesAndDefaultRemainsFlat)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
    const std::span<const std::byte> packet = custom_packet();
    MetaStore flat;
    const XmpDecodeResult flat_result = decode_xmp_packet(packet, flat);
    ASSERT_EQ(flat_result.status, XmpDecodeStatus::Ok);
    EXPECT_EQ(flat_result.entries_decoded, 7U);
    for (const Entry& entry : flat.entries())
        EXPECT_EQ(xmp_container_kind(entry), XmpContainerKind::None);
    bool flat_custom_text_trimmed = false;
    for (const Entry& entry : flat.entries()) {
        if (entry.key.kind != MetaKeyKind::XmpProperty
            || arena_string(flat.arena(),
                            entry.key.data.xmp_property.property_path)
                   != "Record/nsu_75726e3a746573743a637573746f6d3a6e657374266564:Value") {
            continue;
        }
        const std::span<const std::byte> raw = flat.arena().span(
            entry.value.data.span);
        flat_custom_text_trimmed = as_string(raw) == "A & < > Ω\r\t\nB";
    }
    EXPECT_TRUE(flat_custom_text_trimmed);

    MetaStore structured;
    XmpDecodeOptions options;
    options.preserve_custom_structures = true;
    const XmpDecodeResult structured_result
        = decode_xmp_packet(packet, structured, EntryFlags::None, options);
    ASSERT_EQ(structured_result.status, XmpDecodeStatus::Ok);
    EXPECT_GT(structured_result.entries_decoded, flat_result.entries_decoded);

    bool has_root                     = false;
    bool has_seq                      = false;
    bool has_alt                      = false;
    bool has_bag                      = false;
    bool has_empty_seq                = false;
    bool has_encoded_nested_path      = false;
    bool has_empty_text_for_container = false;
    bool has_exact_custom_text        = false;
    for (const Entry& entry : structured.entries()) {
        if (entry.key.kind != MetaKeyKind::XmpProperty)
            continue;
        const std::string_view path
            = arena_string(structured.arena(),
                           entry.key.data.xmp_property.property_path);
        const XmpContainerKind kind = xmp_container_kind(entry);
        has_root |= path == "Record" && kind == XmpContainerKind::Struct;
        has_seq |= path == "Record/Items" && kind == XmpContainerKind::Seq;
        has_alt |= path == "Record/Items[1]"
                   && kind == XmpContainerKind::LangAlt;
        has_bag |= path == "Record/Bag" && kind == XmpContainerKind::Bag;
        has_empty_seq |= path == "Record/Empty"
                         && kind == XmpContainerKind::Seq;
        has_encoded_nested_path
            |= path
               == "Record/nsu_75726e3a746573743a637573746f6d3a6e657374266564:Value";
        has_empty_text_for_container |= path == "Record/Empty"
                                        && entry.value.kind
                                               == MetaValueKind::Text;
        if (path
                == "Record/nsu_75726e3a746573743a637573746f6d3a6e657374266564:Value"
            && entry.value.kind == MetaValueKind::Text) {
            const std::span<const std::byte> raw = structured.arena().span(
                entry.value.data.span);
            has_exact_custom_text = as_string(raw) == "  A & < > Ω\r\t\nB  ";
        }
    }
    EXPECT_TRUE(has_root);
    EXPECT_TRUE(has_seq);
    EXPECT_TRUE(has_alt);
    EXPECT_TRUE(has_bag);
    EXPECT_TRUE(has_empty_seq);
    EXPECT_TRUE(has_encoded_nested_path);
    EXPECT_FALSE(has_empty_text_for_container);
    EXPECT_TRUE(has_exact_custom_text);
    EXPECT_TRUE(has_text_at(structured, "Record/Items[1][@xml:lang=en-US]",
                            "  item & <Ω\r\n  "));
    EXPECT_TRUE(has_text_at(structured, "Record/Items[1][@xml:lang=x-default]",
                            "default"));
    EXPECT_TRUE(has_text_at(structured, "Record/Items[2][@xml:lang=x-default]",
                            "second item"));
    EXPECT_TRUE(has_text_at(structured, "Record/Bag[1]", "one"));
    EXPECT_TRUE(has_text_at(structured, "Record/Bag[2]", "two"));
    const std::vector<std::string> expected_signature = tree_signature(
        structured);

    structured.finalize();
    XmpPortableOptions portable;
    portable.include_existing_xmp = true;
    portable.existing_namespace_policy
        = XmpExistingNamespacePolicy::PreserveCustom;
    const XmpDumpResult measured = dump_xmp_portable(structured, {}, portable);
    ASSERT_EQ(measured.status, XmpDumpStatus::OutputTruncated);
    std::vector<std::byte> output(static_cast<size_t>(measured.needed));
    const XmpDumpResult emitted = dump_xmp_portable(structured, output,
                                                    portable);
    ASSERT_EQ(emitted.status, XmpDumpStatus::Ok);
    const std::string_view xml = as_string(
        std::span<const std::byte>(output.data(), output.size()));
    EXPECT_NE(xml.find("rdf:parseType=\"Resource\""), std::string_view::npos);
    EXPECT_NE(xml.find("<rdf:Seq>"), std::string_view::npos);
    EXPECT_NE(xml.find("<rdf:Bag>"), std::string_view::npos);
    EXPECT_NE(xml.find("<rdf:Alt>"), std::string_view::npos);
    EXPECT_NE(xml.find("&#13;"), std::string_view::npos);

    MetaStore roundtrip;
    XmpDecodeOptions preserve_roundtrip;
    preserve_roundtrip.preserve_custom_structures = true;
    const std::span<const std::byte> rendered_packet(
        reinterpret_cast<const std::byte*>(xml.data()), xml.size());
    const XmpDecodeResult roundtrip_result
        = decode_xmp_packet(rendered_packet, roundtrip, EntryFlags::None,
                            preserve_roundtrip);
    ASSERT_EQ(roundtrip_result.status, XmpDecodeStatus::Ok);
    EXPECT_EQ(tree_signature(roundtrip), expected_signature);
    EXPECT_TRUE(has_text_at(
        roundtrip,
        "Record/nsu_75726e3a746573743a637573746f6d3a6e657374266564:Value",
        "  A & < > Ω\r\t\nB  "));

    static constexpr std::string_view kStandardArray
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:dc='http://purl.org/dc/elements/1.1/'>"
          "<rdf:RDF><rdf:Description><dc:creator><rdf:Seq>"
          "<rdf:li>Creator</rdf:li></rdf:Seq></dc:creator>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";
    const std::span<const std::byte> standard_packet(
        reinterpret_cast<const std::byte*>(kStandardArray.data()),
        kStandardArray.size());
    MetaStore standard_store;
    const XmpDecodeResult standard_result
        = decode_xmp_packet(standard_packet, standard_store, EntryFlags::None,
                            options);
    EXPECT_EQ(standard_result.status, XmpDecodeStatus::Ok);
    EXPECT_EQ(standard_result.entries_decoded, 1U);
    for (const Entry& entry : standard_store.entries())
        EXPECT_EQ(xmp_container_kind(entry), XmpContainerKind::None);
}

TEST(XmpStructureIo,
     StandardProjectionKeepsExplicitCreateDateAndUpdatesRationalPatchWidth)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);

    Entry digitized_date;
    digitized_date.key   = make_exif_tag_key(store.arena(), "exififd", 0x9004U);
    digitized_date.value = make_text(store.arena(), "2015:02:03 04:05:07",
                                     TextEncoding::Ascii);
    digitized_date.origin.block = block;
    ASSERT_NE(store.add_entry(digitized_date), kInvalidEntryId);

    Entry digitized_fraction;
    digitized_fraction.key   = make_exif_tag_key(store.arena(), "exififd",
                                                 0x9292U);
    digitized_fraction.value = make_text(store.arena(), "0012",
                                         TextEncoding::Ascii);
    digitized_fraction.origin.block = block;
    ASSERT_NE(store.add_entry(digitized_fraction), kInvalidEntryId);

    Entry digitized_offset;
    digitized_offset.key = make_exif_tag_key(store.arena(), "exififd", 0x9012U);
    digitized_offset.value        = make_text(store.arena(), "+01:00",
                                              TextEncoding::Ascii);
    digitized_offset.origin.block = block;
    ASSERT_NE(store.add_entry(digitized_offset), kInvalidEntryId);

    Entry authored_create_date;
    authored_create_date.key
        = make_xmp_property_key(store.arena(), "http://ns.adobe.com/xap/1.0/",
                                "CreateDate");
    authored_create_date.value
        = make_text(store.arena(), "1998-07-06T05:04:03Z", TextEncoding::Utf8);
    authored_create_date.origin.block = block;
    ASSERT_NE(store.add_entry(authored_create_date), kInvalidEntryId);

    Entry x_resolution;
    x_resolution.key   = make_exif_tag_key(store.arena(), "ifd0", 0x011AU);
    x_resolution.value = make_urational(72U, 1U);
    x_resolution.origin.block = block;
    ASSERT_NE(store.add_entry(x_resolution), kInvalidEntryId);
    store.finalize();

    XmpPortableOptions options;
    options.profile              = XmpPortableProfile::Standard;
    options.include_existing_xmp = true;
    std::array<std::byte, 4096U> output {};
    detail::XmpScalarPatchSlot slot { "http://ns.adobe.com/tiff/1.0/",
                                      "XResolution" };
    const XmpDumpResult result = detail::dump_xmp_portable_for_patch(
        store, output, options,
        std::span<detail::XmpScalarPatchSlot>(&slot, 1U));
    ASSERT_EQ(result.status, XmpDumpStatus::Ok);
    const std::string_view xml = as_string(
        std::span<const std::byte>(output.data(),
                                   static_cast<size_t>(result.written)));

    EXPECT_NE(xml.find("<exif:DateTimeDigitized>2015-02-03T04:05:07.0012+01:00"
                       "</exif:DateTimeDigitized>"),
              std::string_view::npos);
    const size_t create_date_pos = xml.find("<xmp:CreateDate>");
    ASSERT_NE(create_date_pos, std::string_view::npos);
    EXPECT_EQ(xml.find("<xmp:CreateDate>", create_date_pos + 1U),
              std::string_view::npos);
    EXPECT_NE(xml.find("<xmp:CreateDate>1998-07-06T05:04:03Z</xmp:CreateDate>"),
              std::string_view::npos);
    ASSERT_EQ(slot.matches, 1U);
    ASSERT_EQ(slot.byte_width, 4U);
    ASSERT_LE(slot.byte_offset + slot.byte_width, result.written);
    EXPECT_EQ(xml.substr(static_cast<size_t>(slot.byte_offset),
                         static_cast<size_t>(slot.byte_width)),
              "72/1");
}

TEST(XmpStructureIo, CustomMixedContentAndUnsupportedQualifiersFailClearly)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
    static constexpr std::string_view kPrefixSuffix
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:m='urn:test:custom:root'><rdf:RDF><rdf:Description>"
          "<m:Record>prefix<m:Child/>suffix</m:Record>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";
    static constexpr std::string_view kArrayText
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:m='urn:test:custom:root'><rdf:RDF><rdf:Description>"
          "<m:Values><rdf:Seq>unexpected<rdf:li>value</rdf:li>"
          "</rdf:Seq></m:Values>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";
    static constexpr std::string_view kResource
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:m='urn:test:custom:root'><rdf:RDF><rdf:Description>"
          "<m:Resource rdf:resource='urn:test:value'/>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";
    static constexpr std::string_view kQualifier
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:m='urn:test:custom:root'><rdf:RDF><rdf:Description>"
          "<m:Value rdf:type='urn:test:type'>value</m:Value>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";

    const std::array<std::string_view, 4U> packets = {
        kPrefixSuffix,
        kArrayText,
        kResource,
        kQualifier,
    };
    XmpDecodeOptions options;
    options.preserve_custom_structures = true;
    for (const std::string_view packet : packets) {
        MetaStore store;
        const std::span<const std::byte> bytes(
            reinterpret_cast<const std::byte*>(packet.data()), packet.size());
        const XmpDecodeResult result
            = decode_xmp_packet(bytes, store, EntryFlags::None, options);
        EXPECT_EQ(result.status, XmpDecodeStatus::Unsupported);
    }
}

TEST(XmpStructureIo, AcceptsLegacyRelativeNamespacesOnScalarElements)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for scalar decode readback.";
#endif
    static constexpr std::string_view xml
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:m='MSImagingV1' xmlns:c='Camera/'>"
          "<rdf:RDF><rdf:Description m:Mode='sample'>"
          "<m:PipelineVersion>4</m:PipelineVersion>"
          "<c:Camera>rear</c:Camera>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";
    XmpDecodeOptions options;
    options.preserve_custom_structures = true;
    MetaStore decoded;
    const auto packet = std::as_bytes(std::span(xml));
    ASSERT_EQ(
        decode_xmp_packet(packet, decoded, EntryFlags::None, options).status,
        XmpDecodeStatus::Ok);
    decoded.finalize();
    EXPECT_TRUE(has_text_at(decoded, "Mode", "sample", "MSImagingV1"));
    EXPECT_TRUE(has_text_at(decoded, "PipelineVersion", "4", "MSImagingV1"));
    EXPECT_TRUE(has_text_at(decoded, "Camera", "rear", "Camera/"));
    const auto rendered = render_custom_tree(decoded);
    ASSERT_FALSE(rendered.empty());
    MetaStore reread;
    ASSERT_EQ(
        decode_xmp_packet(rendered, reread, EntryFlags::None, options).status,
        XmpDecodeStatus::Ok);
    EXPECT_EQ(tree_signature(reread), tree_signature(decoded));
}

TEST(XmpStructureIo, CustomAttributesMixedArraysAndRelativeNamespacesRoundtrip)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
    static constexpr std::string_view kAttributesAndRelativeNamespace
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:m='urn:test:custom:root' xmlns:c='Camera/'>"
          "<rdf:RDF><rdf:Description>"
          "<m:Record rdf:parseType='Resource'>"
          "<m:Area c:x=' 0.25 '/>"
          "<c:Camera>rear</c:Camera>"
          "</m:Record>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";
    static constexpr std::string_view kMixedSequence
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:m='urn:test:custom:root'>"
          "<rdf:RDF><rdf:Description>"
          "<m:Items><rdf:Seq>"
          "<rdf:li>text item</rdf:li>"
          "<rdf:li rdf:parseType='Resource'><m:Label>structured item</m:Label>"
          "</rdf:li>"
          "</rdf:Seq></m:Items>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";

    const std::array<std::string_view, 2U> packets = {
        kAttributesAndRelativeNamespace,
        kMixedSequence,
    };
    XmpDecodeOptions preserve;
    preserve.preserve_custom_structures = true;
    for (size_t index = 0U; index < packets.size(); ++index) {
        MetaStore decoded;
        const std::span<const std::byte> packet(
            reinterpret_cast<const std::byte*>(packets[index].data()),
            packets[index].size());
        const XmpDecodeResult result
            = decode_xmp_packet(packet, decoded, EntryFlags::None, preserve);
        EXPECT_EQ(result.status, XmpDecodeStatus::Ok) << index;
        if (result.status != XmpDecodeStatus::Ok)
            continue;
        const std::vector<std::string> expected = tree_signature(decoded);
        decoded.finalize();
        const std::vector<std::byte> rendered = render_custom_tree(decoded);
        ASSERT_FALSE(rendered.empty()) << index;
        const std::string_view xml = as_string(rendered);
        if (index == 0U) {
            EXPECT_TRUE(has_text_at(decoded, "Record/Area/nsu_43616d6572612f:x",
                                    " 0.25 "));
            EXPECT_TRUE(has_text_at(decoded, "Record/nsu_43616d6572612f:Camera",
                                    "rear"));
            EXPECT_NE(xml.find("Camera/"), std::string_view::npos);
        } else {
            EXPECT_TRUE(has_text_at(decoded, "Items[1]", "text item"));
            EXPECT_TRUE(
                has_text_at(decoded, "Items[2]/Label", "structured item"));
        }

        MetaStore roundtrip;
        const XmpDecodeResult roundtrip_result
            = decode_xmp_packet(rendered, roundtrip, EntryFlags::None,
                                preserve);
        ASSERT_EQ(roundtrip_result.status, XmpDecodeStatus::Ok) << index;
        EXPECT_EQ(tree_signature(roundtrip), expected) << index;
    }
}

TEST(XmpStructureIo, PromotesScalarIptcCoreTextAndCodeLists)
{
    constexpr std::string_view core
        = "http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/";
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    add_text(&store, block, core, "AltTextAccessibility", "Portrait");
    add_text(&store, block, core, "ExtDescrAccessibility", "Facing the camera");
    add_text(&store, block, core, "IntellectualGenre", "Reportage");
    add_text(&store, block, core, "Scene", "010100");
    add_text(&store, block, core, "SubjectCode", "01002003");
    store.finalize();
    const auto packet = render_custom_tree(store);
    const auto xml    = as_string(packet);
    ASSERT_FALSE(xml.empty());
    EXPECT_NE(
        xml.find(
            "<Iptc4xmpCore:IntellectualGenre>Reportage</Iptc4xmpCore:IntellectualGenre>"),
        xml.npos);
    EXPECT_NE(xml.find("xml:lang=\"x-default\">Portrait</rdf:li>"), xml.npos);
    EXPECT_NE(xml.find("xml:lang=\"x-default\">Facing the camera</rdf:li>"),
              xml.npos);
    EXPECT_NE(xml.find("<rdf:li>010100</rdf:li>"), xml.npos);
    EXPECT_NE(xml.find("<rdf:li>01002003</rdf:li>"), xml.npos);
    EXPECT_NE(xml.find("<rdf:Bag>"), xml.npos);
    EXPECT_EQ(xml.find("<rdf:Seq>"), xml.npos);
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    MetaStore decoded;
    ASSERT_EQ(decode_xmp_packet(packet, decoded).status, XmpDecodeStatus::Ok);
    EXPECT_TRUE(has_text_at(decoded,
                            "AltTextAccessibility[@xml:lang=x-default]",
                            "Portrait", core));
    EXPECT_TRUE(has_text_at(decoded,
                            "ExtDescrAccessibility[@xml:lang=x-default]",
                            "Facing the camera", core));
    EXPECT_TRUE(has_text_at(decoded, "Scene[1]", "010100", core));
    EXPECT_TRUE(has_text_at(decoded, "SubjectCode[1]", "01002003", core));
#endif
}

TEST(XmpStructureIo, FlatIptcImageRegionShapesSerializeAndReadBack)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);

    // Deliberately add sparse region and vertex indices out of order. The
    // portable array positions must follow numeric selector order.
    add_text(&store, block, kIptc4xmpExtNs, "ImageRegion[10]/rId", "region-10");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[10]/Name[@xml:lang=en-US]", "Polygon");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[10]/RegionBoundary/rbShape", "polygon");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[10]/RegionBoundary/rbUnit", "relative");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[10]/RegionBoundary/rbVertices[10]/rbX", "0.75");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[10]/RegionBoundary/rbVertices[10]/rbY", "0.63");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[10]/RegionBoundary/rbVertices[3]/rbX", "0.25");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[10]/RegionBoundary/rbVertices[3]/rbY", "0.44");
    add_text(&store, block, kIptc4xmpExtNs, "ImageRegion[2]/rId", "region-2");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[2]/Name[@xml:lang=x-default]", "Face");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[2]/RegionBoundary/rbShape", "rectangle");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[2]/RegionBoundary/rbUnit", "relative");
    add_text(&store, block, kIptc4xmpExtNs, "ImageRegion[2]/RegionBoundary/rbX",
             "0.2");
    add_text(&store, block, kIptc4xmpExtNs, "ImageRegion[2]/RegionBoundary/rbY",
             "0.1");
    add_text(&store, block, kIptc4xmpExtNs, "ImageRegion[2]/RegionBoundary/rbW",
             "0.3");
    add_text(&store, block, kIptc4xmpExtNs, "ImageRegion[2]/RegionBoundary/rbH",
             "0.4");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[2]/RegionBoundary/rbRx", "0.05");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[2]/rRole[1]/Name[@xml:lang=x-default]", "subject");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[2]/rRole[1]/xmp:Identifier[1]", "urn:example:role");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[2]/rCtype[1]/Name[@xml:lang=x-default]", "face");
    add_text(&store, block, kIptc4xmpExtNs,
             "ImageRegion[2]/rCtype[1]/xmp:Identifier[1]", "urn:example:type");
    store.finalize();

    for (const Entry& entry : store.entries())
        EXPECT_EQ(xmp_container_kind(entry), XmpContainerKind::None);

    XmpPortableOptions options;
    options.include_existing_xmp = true;
    options.existing_namespace_policy
        = XmpExistingNamespacePolicy::KnownPortableOnly;
    options.structures.max_nodes = 1U;
    const XmpDumpResult measured = dump_xmp_portable(store, {}, options);
    ASSERT_EQ(measured.status, XmpDumpStatus::OutputTruncated);
    std::vector<std::byte> output(static_cast<size_t>(measured.needed));
    const XmpDumpResult emitted = dump_xmp_portable(store, output, options);
    ASSERT_EQ(emitted.status, XmpDumpStatus::Ok);
    const std::string_view xml = as_string(
        std::span<const std::byte>(output.data(), output.size()));
    EXPECT_NE(xml.find("<Iptc4xmpExt:ImageRegion>"), std::string_view::npos);
    EXPECT_NE(xml.find("<rdf:Bag>"), std::string_view::npos);
    EXPECT_NE(xml.find("<rdf:Seq>"), std::string_view::npos);
    EXPECT_NE(xml.find(
                  "<Iptc4xmpExt:RegionBoundary rdf:parseType=\"Resource\">"),
              std::string_view::npos);
    EXPECT_NE(xml.find("<Iptc4xmpExt:rRole>"), std::string_view::npos);
    EXPECT_NE(xml.find("<Iptc4xmpExt:rCtype>"), std::string_view::npos);
    const size_t region_two = xml.find("region-2");
    const size_t region_ten = xml.find("region-10");
    ASSERT_NE(region_two, std::string_view::npos);
    ASSERT_NE(region_ten, std::string_view::npos);
    EXPECT_LT(region_two, region_ten);
    const size_t vertex_three = xml.find(">0.25</Iptc4xmpExt:rbX>");
    const size_t vertex_ten   = xml.find(">0.75</Iptc4xmpExt:rbX>");
    ASSERT_NE(vertex_three, std::string_view::npos);
    ASSERT_NE(vertex_ten, std::string_view::npos);
    EXPECT_LT(vertex_three, vertex_ten);

#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    MetaStore decoded;
    const std::span<const std::byte> packet(reinterpret_cast<const std::byte*>(
                                                xml.data()),
                                            xml.size());
    ASSERT_EQ(decode_xmp_packet(packet, decoded).status, XmpDecodeStatus::Ok);
    EXPECT_TRUE(
        has_text_at(decoded, "ImageRegion[1]/rId", "region-2", kIptc4xmpExtNs));
    EXPECT_TRUE(has_text_at(decoded, "ImageRegion[1]/Name[@xml:lang=x-default]",
                            "Face", kIptc4xmpExtNs));
    EXPECT_TRUE(has_text_at(decoded, "ImageRegion[1]/RegionBoundary/rbRx",
                            "0.05", kIptc4xmpExtNs));
    EXPECT_TRUE(has_text_at(decoded,
                            "ImageRegion[1]/rRole[1]/xmp:Identifier[1]",
                            "urn:example:role", kIptc4xmpExtNs));
    EXPECT_TRUE(
        has_text_at(decoded,
                    "ImageRegion[1]/rCtype[1]/Name[@xml:lang=x-default]",
                    "face", kIptc4xmpExtNs));
    EXPECT_TRUE(has_text_at(decoded,
                            "ImageRegion[2]/RegionBoundary/rbVertices[1]/rbX",
                            "0.25", kIptc4xmpExtNs));
    EXPECT_TRUE(has_text_at(decoded,
                            "ImageRegion[2]/RegionBoundary/rbVertices[2]/rbY",
                            "0.63", kIptc4xmpExtNs));
#endif
}

TEST(XmpStructureIo, LocalizedRegionFieldsRetainTheirOwnNamespace)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    constexpr std::string_view standard
        = "ImageRegion[1]/Name[@xml:lang=x-default]";
    constexpr std::string_view custom
        = "ImageRegion[1]/nsu_75726e3a6c6162:Name[@xml:lang=fr]";
    const auto first  = add_text(&store, block, kIptc4xmpExtNs, standard,
                                 "Face");
    const auto second = add_text(&store, block, kIptc4xmpExtNs, custom,
                                 "Visage");
    store.finalize();

    XmpSidecarRequest request;
    request.format               = XmpSidecarFormat::Portable;
    request.include_existing_xmp = true;
    request.portable_existing_namespace_policy
        = XmpExistingNamespacePolicy::PreserveCustom;
    request.portable_preferred_prefixes = { { "urn:lab", "lab" } };
    std::vector<std::byte> output;
    std::vector<detail::ProjectionOutcome> outcomes(store.entries().size());
    ASSERT_EQ(detail::dump_xmp_sidecar_tracked(store, &output, request, outcomes)
                  .status,
              XmpDumpStatus::Ok);
    EXPECT_EQ(outcomes[first], detail::ProjectionOutcome::Emitted);
    EXPECT_EQ(outcomes[second], detail::ProjectionOutcome::Emitted);
    const std::string_view xml = as_string(output);
    EXPECT_NE(xml.find("xmlns:lab=\"urn:lab\""), std::string_view::npos);
    EXPECT_NE(xml.find("<Iptc4xmpExt:Name>"), std::string_view::npos);
    EXPECT_NE(xml.find("<lab:Name>"), std::string_view::npos);
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    MetaStore decoded;
    XmpDecodeOptions decode;
    decode.preserve_custom_structures = true;
    ASSERT_EQ(
        decode_xmp_packet(output, decoded, EntryFlags::None, decode).status,
        XmpDecodeStatus::Ok);
    EXPECT_TRUE(has_text_at(decoded, standard, "Face", kIptc4xmpExtNs));
    EXPECT_TRUE(has_text_at(decoded, custom, "Visage", kIptc4xmpExtNs));
#endif

    request.portable_existing_namespace_policy
        = XmpExistingNamespacePolicy::KnownPortableOnly;
    ASSERT_EQ(detail::dump_xmp_sidecar_tracked(store, &output, request, outcomes)
                  .status,
              XmpDumpStatus::Ok);
    EXPECT_EQ(outcomes[first], detail::ProjectionOutcome::Emitted);
    EXPECT_EQ(outcomes[second], detail::ProjectionOutcome::Filtered);
    const std::string_view filtered = as_string(output);
    EXPECT_EQ(filtered.find("urn:lab"), std::string_view::npos);
    EXPECT_EQ(filtered.find("Visage"), std::string_view::npos);
    EXPECT_NE(filtered.find("Face"), std::string_view::npos);
}

TEST(XmpStructureIo, UnsupportedFlatIptcImageRegionPathIsTransactional)
{
    for (const auto path :
         { "ImageRegion[1]/RegionBoundary/Unsupported/Leaf",
           "ImageRegion[1]/rId/", "ImageRegion[1][2]/rId",
           "ImageRegion[1]/RegionBoundary/rbVertices[1][2]/rbX",
           "ImageRegion[1]/nsu_00:Name[@xml:lang=en]" }) {
        SCOPED_TRACE(path);
        MetaStore store;
        const BlockId block = store.add_block(BlockInfo {});
        ASSERT_NE(block, kInvalidBlockId);
        add_text(&store, block, kIptc4xmpExtNs, "ImageRegion[1]/rId",
                 "region-1");
        add_text(&store, block, kIptc4xmpExtNs, path, "reject");
        store.finalize();

        XmpPortableOptions options;
        options.include_existing_xmp = true;
        std::array<std::byte, 16U> output;
        output.fill(std::byte { 0x5a });
        const XmpDumpResult rejected = dump_xmp_portable(store, output,
                                                         options);
        EXPECT_EQ(rejected.status, XmpDumpStatus::InvalidMetadata);
        bool unchanged = true;
        for (const std::byte value : output)
            unchanged = unchanged && value == std::byte { 0x5a };
        EXPECT_TRUE(unchanged);

        options.include_existing_xmp = false;
        const XmpDumpResult filtered = dump_xmp_portable(store, {}, options);
        EXPECT_EQ(filtered.status, XmpDumpStatus::OutputTruncated);
    }
}

TEST(XmpStructureIo, FlatIptcImageRegionProjectionAndFiltering)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    const EntryId first     = add_text(&store, block, kIptc4xmpExtNs,
                                       "ImageRegion[2]/rId", "face");
    const EntryId duplicate = add_text(&store, block, kIptc4xmpExtNs,
                                       "ImageRegion[2]/rId", "face");
    const EntryId conflict  = add_text(&store, block, kIptc4xmpExtNs,
                                       "ImageRegion[2]/rId", "subject");
    store.finalize();

    XmpSidecarRequest request;
    request.format               = XmpSidecarFormat::Portable;
    request.include_existing_xmp = true;
    request.include_exif         = false;
    request.include_iptc         = false;
    request.portable_profile     = XmpPortableProfile::Standard;
    request.portable_existing_standard_namespace_policy
        = XmpExistingStandardNamespacePolicy::CanonicalizeManaged;
    std::vector<std::byte> output;
    std::vector<detail::ProjectionOutcome> outcomes(store.entries().size());
    const XmpDumpResult projected
        = detail::dump_xmp_sidecar_tracked(store, &output, request, outcomes);
    ASSERT_EQ(projected.status, XmpDumpStatus::Ok);
    const std::string_view xml(reinterpret_cast<const char*>(output.data()),
                               output.size());
    EXPECT_NE(xml.find("<Iptc4xmpExt:ImageRegion>"), std::string_view::npos);
    EXPECT_EQ(outcomes[first], detail::ProjectionOutcome::Emitted);
    EXPECT_EQ(outcomes[duplicate], detail::ProjectionOutcome::Equivalent);
    EXPECT_EQ(outcomes[conflict], detail::ProjectionOutcome::Conflict);

    XmpPortableOptions filtered_options;
    std::array<std::byte, 4096U> filtered_output {};
    const XmpDumpResult filtered = dump_xmp_portable(store, filtered_output,
                                                     filtered_options);
    ASSERT_EQ(filtered.status, XmpDumpStatus::Ok);
    const std::string_view filtered_xml = as_string(
        std::span<const std::byte>(filtered_output.data(),
                                   static_cast<size_t>(filtered.written)));
    EXPECT_EQ(filtered_xml.find("ImageRegion"), std::string_view::npos);
    EXPECT_EQ(filtered_xml.find("Iptc4xmpExt"), std::string_view::npos);
}

TEST(XmpStructureIo, FlatIptcImageRegionCoexistsWithCustomStructureLimits)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    add_container(&store, block, kRootNs, "Record", XmpContainerKind::Struct);
    add_text(&store, block, kRootNs, "Record/Value", "custom");
    add_text(&store, block, kIptc4xmpExtNs, "ImageRegion[1]/rId", "region-1");
    store.finalize();

    XmpPortableOptions options;
    options.include_existing_xmp = true;
    options.existing_namespace_policy
        = XmpExistingNamespacePolicy::PreserveCustom;
    options.existing_standard_namespace_policy
        = XmpExistingStandardNamespacePolicy::CanonicalizeManaged;
    options.profile                      = XmpPortableProfile::Standard;
    options.structures.max_nodes         = 2U;
    options.structures.max_request_bytes = 128U;
    const XmpDumpResult measured = dump_xmp_portable(store, {}, options);
    ASSERT_EQ(measured.status, XmpDumpStatus::OutputTruncated);
    std::vector<std::byte> output(static_cast<size_t>(measured.needed));
    const XmpDumpResult emitted = dump_xmp_portable(store, output, options);
    ASSERT_EQ(emitted.status, XmpDumpStatus::Ok);
    const std::string_view xml = as_string(
        std::span<const std::byte>(output.data(),
                                   static_cast<size_t>(emitted.written)));
    EXPECT_NE(xml.find("xmlns:Iptc4xmpExt=\""), std::string_view::npos);
    EXPECT_NE(xml.find("<Iptc4xmpExt:ImageRegion>"), std::string_view::npos);
    EXPECT_NE(xml.find("xmlns:omns1=\"urn:test:custom:root\""),
              std::string_view::npos);
    EXPECT_NE(xml.find("<omns1:Record rdf:parseType=\"Resource\">"),
              std::string_view::npos);
    EXPECT_NE(xml.find("<omns1:Value>custom</omns1:Value>"),
              std::string_view::npos);
}

TEST(XmpStructureIo, FlatIptcImageRegionChargesActualValueSpanBytes)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    const std::string too_large(16U * 1024U * 1024U + 1U, 'x');
    add_text(&store, block, kIptc4xmpExtNs, "ImageRegion[1]/rId", too_large);
    store.finalize();

    XmpPortableOptions options;
    options.include_existing_xmp = true;
    std::array<std::byte, 32U> output;
    output.fill(std::byte { 0x5a });
    const std::array<std::byte, 32U> initial = output;
    const XmpDumpResult rejected = dump_xmp_portable(store, output, options);
    EXPECT_EQ(rejected.status, XmpDumpStatus::LimitExceeded);
    EXPECT_EQ(output, initial);
}

TEST(XmpStructureIo, CustomRegionListDescriptionAttributesRoundtrip)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
    static constexpr std::array<std::string_view, 6U> kContainers = {
        "Seq", "Seq", "Seq", "Bag", "Bag", "Bag",
    };
    static constexpr std::array<uint32_t, 6U> kRegionCounts = {
        1U, 2U, 3U, 1U, 2U, 3U,
    };
    XmpDecodeOptions preserve;
    preserve.preserve_custom_structures = true;
    for (size_t index = 0U; index < kContainers.size(); ++index) {
        const std::string packet_text
            = make_region_list_packet(kContainers[index], kRegionCounts[index]);
        const std::span<const std::byte> packet(
            reinterpret_cast<const std::byte*>(packet_text.data()),
            packet_text.size());
        MetaStore decoded;
        const XmpDecodeResult result
            = decode_xmp_packet(packet, decoded, EntryFlags::None, preserve);
        EXPECT_EQ(result.status, XmpDecodeStatus::Ok) << index;
        if (result.status != XmpDecodeStatus::Ok)
            continue;

        const std::vector<std::string> expected = tree_signature(decoded);
        bool has_region_type                    = false;
        bool has_area_x                         = false;
        bool has_confidence                     = false;
        bool has_dimension                      = false;
        for (const std::string& item : expected) {
            has_region_type |= item.find("/Type|TSample") != std::string::npos;
            has_area_x |= item.find("/Area/") != std::string::npos
                          && item.ends_with(":x|T2");
            has_confidence |= item.find("ConfidenceLevel|T3")
                              != std::string::npos;
            has_dimension |= item.find("AppliedToDimensions/stDim:w|T3")
                             != std::string::npos;
        }
        EXPECT_TRUE(has_region_type) << index;
        EXPECT_TRUE(has_area_x) << index;
        EXPECT_TRUE(has_confidence) << index;
        EXPECT_TRUE(has_dimension) << index;

        decoded.finalize();
        const std::vector<std::byte> rendered = render_custom_tree(decoded);
        ASSERT_FALSE(rendered.empty()) << index;
        MetaStore roundtrip;
        const XmpDecodeResult roundtrip_result
            = decode_xmp_packet(rendered, roundtrip, EntryFlags::None,
                                preserve);
        ASSERT_EQ(roundtrip_result.status, XmpDecodeStatus::Ok) << index;
        EXPECT_EQ(tree_signature(roundtrip), expected) << index;
    }

    static constexpr std::string_view kUnsupportedDescriptionControl
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:mwg-rs='http://www.metadataworkinggroup.com/schemas/regions/'>"
          "<rdf:RDF><rdf:Description><mwg-rs:Regions "
          "rdf:parseType='Resource'><mwg-rs:RegionList><rdf:Seq><rdf:li>"
          "<rdf:Description rdf:about='urn:example:control' "
          "mwg-rs:Type='Sample'/></rdf:li></rdf:Seq></mwg-rs:RegionList>"
          "</mwg-rs:Regions></rdf:Description></rdf:RDF></x:xmpmeta>";
    MetaStore unsupported;
    const std::span<const std::byte> unsupported_packet(
        reinterpret_cast<const std::byte*>(
            kUnsupportedDescriptionControl.data()),
        kUnsupportedDescriptionControl.size());
    EXPECT_EQ(decode_xmp_packet(unsupported_packet, unsupported,
                                EntryFlags::None, preserve)
                  .status,
              XmpDecodeStatus::Unsupported);

    static constexpr std::string_view kDuplicateDescriptionField
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:mwg-rs='http://www.metadataworkinggroup.com/schemas/regions/'>"
          "<rdf:RDF><rdf:Description><mwg-rs:Regions "
          "rdf:parseType='Resource'><mwg-rs:RegionList><rdf:Seq><rdf:li>"
          "<rdf:Description mwg-rs:Type='Sample'><mwg-rs:Type>Other</mwg-rs:Type>"
          "</rdf:Description></rdf:li></rdf:Seq></mwg-rs:RegionList>"
          "</mwg-rs:Regions></rdf:Description></rdf:RDF></x:xmpmeta>";
    MetaStore duplicate;
    const std::span<const std::byte> duplicate_packet(
        reinterpret_cast<const std::byte*>(kDuplicateDescriptionField.data()),
        kDuplicateDescriptionField.size());
    EXPECT_EQ(decode_xmp_packet(duplicate_packet, duplicate, EntryFlags::None,
                                preserve)
                  .status,
              XmpDecodeStatus::Malformed);
}

TEST(XmpStructureIo, QualifiedArrayItemsKeepValueFieldsAndRdfType)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
    static constexpr std::array<bool, 2U> kNestedRoot       = { false, true };
    static constexpr std::array<uint32_t, 2U> kCameraCounts = { 1U, 2U };
    XmpDecodeOptions preserve;
    preserve.preserve_custom_structures = true;
    for (size_t index = 0U; index < kNestedRoot.size(); ++index) {
        const std::string packet_text
            = make_qualified_profile_packet(kNestedRoot[index],
                                            kCameraCounts[index]);
        const std::span<const std::byte> packet(
            reinterpret_cast<const std::byte*>(packet_text.data()),
            packet_text.size());
        MetaStore decoded;
        ASSERT_EQ(decode_xmp_packet(packet, decoded, EntryFlags::None, preserve)
                      .status,
                  XmpDecodeStatus::Ok)
            << index;
        const std::string root = kNestedRoot[index] ? "Group/Profiles[1]"
                                                    : "Profiles[1]";
        EXPECT_TRUE(has_text_at(decoded, root + "/?rdf:type",
                                "test:DeviceProfile",
                                "http://ns.google.com/photos/dd/1.0/device/"));
        const auto expected = tree_signature(decoded);
        decoded.finalize();
        const auto rendered = render_custom_tree(decoded);
        ASSERT_FALSE(rendered.empty());
        const auto text  = as_string(rendered);
        const auto value = text.find("<rdf:value rdf:parseType=\"Resource\">");
        const auto end   = text.find("</rdf:value>");
        const auto type  = text.find("<rdf:type>test:DeviceProfile</rdf:type>");
        ASSERT_NE(type, std::string_view::npos);
        EXPECT_LT(value, text.find(">Sample</"));
        EXPECT_LT(text.find(">Sample</"), end);
        EXPECT_LT(text.find(":CameraIndices>"), end);
        EXPECT_LT(end, type);
        EXPECT_EQ(text.find("?rdf:type"), std::string_view::npos);
        MetaStore reread;
        ASSERT_EQ(decode_xmp_packet(rendered, reread, EntryFlags::None, preserve)
                      .status,
                  XmpDecodeStatus::Ok);
        EXPECT_EQ(tree_signature(reread), expected);
    }
}

TEST(XmpStructureIo, WritesQualifiedBagItemsWithoutInterpretingQualifierText)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    add_container(&store, block, kRootNs, "Items", XmpContainerKind::Bag);
    add_container(&store, block, kRootNs, "Items[1]", XmpContainerKind::Struct);
    add_text(&store, block, kRootNs, "Items[1]/Name", "item");
    add_text(&store, block, kRootNs, "Items[1]/?rdf:type", "urn:a&b<c");
    add_text(&store, block, kRootNs, "Items[2]", "plain text");
    // Removing the final field leaves an empty value with its type intact.
    add_container(&store, block, kRootNs, "Items[3]", XmpContainerKind::Struct);
    add_text(&store, block, kRootNs, "Items[3]/?rdf:type", "empty");
    store.finalize();
    const auto rendered = render_custom_tree(store);
    ASSERT_FALSE(rendered.empty());
    const auto text = as_string(rendered);
    EXPECT_NE(text.find("<rdf:type>urn:a&amp;b&lt;c</rdf:type>"),
              std::string_view::npos);
    EXPECT_NE(text.find("<rdf:li>plain text</rdf:li>"), std::string_view::npos);
    EXPECT_NE(text.find("<rdf:type>empty</rdf:type>"), std::string_view::npos);
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    XmpDecodeOptions options;
    options.preserve_custom_structures = true;
    MetaStore result;
    ASSERT_EQ(
        decode_xmp_packet(rendered, result, EntryFlags::None, options).status,
        XmpDecodeStatus::Ok);
    EXPECT_EQ(tree_signature(result), tree_signature(store));
#endif
}

TEST(XmpStructureIo, RejectsUnsupportedRdfQualification)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
    const std::string start
        = "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:m='urn:tt'><rdf:Description><m:List><rdf:Seq>"
          "<rdf:li rdf:parseType='Resource'>";
    const std::string end
        = "</rdf:li></rdf:Seq></m:List></rdf:Description></rdf:RDF>";
    const std::string value
        = "<rdf:value rdf:parseType='Resource'><m:Name>i</m:Name></rdf:value>";
    const std::string type = "<rdf:type>kind</rdf:type>";
    XmpDecodeOptions bounded;
    bounded.limits.max_value_bytes = 4U;
    const std::string indent(64U, ' ');
    const auto indented = start + "<rdf:value rdf:parseType='Resource'>"
                          + indent + "</rdf:value>" + type + end;
    EXPECT_EQ(decode_custom_status(indented, bounded), XmpDecodeStatus::Ok);
    bounded.limits.max_value_bytes = 3U;
    EXPECT_EQ(decode_custom_status(indented, bounded),
              XmpDecodeStatus::OutputTruncated);
    const std::array<std::string, 14U> cases
        = { value,
            type,
            type + value,
            value + value + type,
            value + type + type,
            value + "<rdf:type> </rdf:type>",
            value + "<rdf:type rdf:resource='urn:t'/>",
            value + "<rdf:type><m:Name>n</m:Name></rdf:type>",
            value + type + "<m:Name>unrelated</m:Name>",
            "<m:Name>prior</m:Name>" + value + type,
            "<rdf:value rdf:parseType='Resource'>text</rdf:value>" + type,
            "<rdf:value rdf:parseType='Resource' m:Extra='q'/>" + type,
            "<rdf:value rdf:parseType='Resource'><rdf:Bag/></rdf:value>" + type,
            "<rdf:value>scalar</rdf:value>" + type };
    for (const auto& body : cases) {
        EXPECT_NE(decode_custom_status(start + body + end, XmpDecodeOptions {}),
                  XmpDecodeStatus::Ok)
            << body;
    }
}

TEST(XmpStructureIo, CustomNamespaceDepthNodeAndRequestHardBounds)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
    static constexpr std::string_view kNamespacePrefix
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' ";
    std::string namespace_packet(kNamespacePrefix);
    namespace_packet.append("xmlns:m='urn:test:custom:root' ");
    for (uint32_t i = 0U; i < 64U; ++i) {
        namespace_packet.append("xmlns:n");
        namespace_packet.append(std::to_string(i));
        namespace_packet.append("='urn:test:nested:");
        namespace_packet.append(std::to_string(i));
        namespace_packet.append("' ");
    }
    namespace_packet.append("><rdf:RDF><rdf:Description>"
                            "<m:Record rdf:parseType='Resource'>");
    for (uint32_t i = 0U; i < 64U; ++i) {
        namespace_packet.append("<n");
        namespace_packet.append(std::to_string(i));
        namespace_packet.append(":Field>");
        namespace_packet.append(std::to_string(i));
        namespace_packet.append("</n");
        namespace_packet.append(std::to_string(i));
        namespace_packet.append(":Field>");
    }
    namespace_packet.append(
        "</m:Record></rdf:Description></rdf:RDF></x:xmpmeta>");
    EXPECT_EQ(decode_custom_status(namespace_packet, XmpDecodeOptions {}),
              XmpDecodeStatus::LimitExceeded);

    // A full custom namespace registry must not exclude unrelated standard roots.
    std::string mixed_packet(kNamespacePrefix);
    mixed_packet.append("xmlns:xmp='http://ns.adobe.com/xap/1.0/' ");
    for (uint32_t i = 0U; i < 64U; ++i) {
        mixed_packet.append("xmlns:n" + std::to_string(i)
                            + "='urn:test:root:" + std::to_string(i) + "' ");
    }
    mixed_packet.append("><rdf:RDF><rdf:Description>");
    for (uint32_t i = 0U; i < 64U; ++i)
        mixed_packet.append("<n" + std::to_string(i)
                            + ":Root rdf:parseType='Resource'/>");
    mixed_packet.append("<xmp:CreatorTool>tool</xmp:CreatorTool>"
                        "</rdf:Description></rdf:RDF></x:xmpmeta>");
    EXPECT_EQ(decode_custom_status(mixed_packet, XmpDecodeOptions {}),
              XmpDecodeStatus::Ok);

    std::string node_packet(kNamespacePrefix);
    node_packet.append(
        "xmlns:m='urn:test:custom:root'><rdf:RDF><rdf:Description>"
        "<m:Record rdf:parseType='Resource'>");
    for (uint32_t i = 0U; i < 4096U; ++i) {
        node_packet.append("<m:Field");
        node_packet.append(std::to_string(i));
        node_packet.append(">v</m:Field");
        node_packet.append(std::to_string(i));
        node_packet.append(">");
    }
    node_packet.append("</m:Record></rdf:Description></rdf:RDF></x:xmpmeta>");
    EXPECT_EQ(decode_custom_status(node_packet, XmpDecodeOptions {}),
              XmpDecodeStatus::LimitExceeded);

    std::string request_packet(kNamespacePrefix);
    request_packet.append(
        "xmlns:m='urn:test:custom:root'><rdf:RDF><rdf:Description>"
        "<m:Value>");
    request_packet.append(16U * 1024U * 1024U + 1U, 'v');
    request_packet.append("</m:Value></rdf:Description></rdf:RDF></x:xmpmeta>");
    XmpDecodeOptions unlimited_text;
    unlimited_text.limits.max_value_bytes       = 0U;
    unlimited_text.limits.max_total_value_bytes = 0U;
    EXPECT_EQ(decode_custom_status(request_packet, unlimited_text),
              XmpDecodeStatus::LimitExceeded);
}

TEST(XmpStructureIo, OptInRejectsEmptyInvalidAndOversizedRootUris)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
    static constexpr std::string_view kEmptyUri
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
          "<rdf:RDF><rdf:Description><Record>value</Record>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";
    static constexpr std::string_view kInvalidUri
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:m='not a uri'><rdf:RDF><rdf:Description>"
          "<m:Record>value</m:Record>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";
    EXPECT_EQ(decode_custom_status(kEmptyUri, XmpDecodeOptions {}),
              XmpDecodeStatus::Unsupported);
    EXPECT_EQ(decode_custom_status(kInvalidUri, XmpDecodeOptions {}),
              XmpDecodeStatus::Unsupported);

    std::string oversized_uri = "urn:";
    oversized_uri.append(4093U, 'x');
    std::string oversized_packet
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' xmlns:m='";
    oversized_packet.append(oversized_uri);
    oversized_packet.append("'><rdf:RDF><rdf:Description>"
                            "<m:Record>value</m:Record>"
                            "</rdf:Description></rdf:RDF></x:xmpmeta>");
    EXPECT_EQ(decode_custom_status(oversized_packet, XmpDecodeOptions {}),
              XmpDecodeStatus::LimitExceeded);
}

TEST(XmpStructureIo, CustomAltWithoutLanguageAndDeclarationLimitsFailClearly)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
    static constexpr std::string_view kNoLanguage
        = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
          "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
          "xmlns:m='urn:test:custom:root'><rdf:RDF><rdf:Description>"
          "<m:Alt><rdf:Alt><rdf:li>value</rdf:li></rdf:Alt></m:Alt>"
          "</rdf:Description></rdf:RDF></x:xmpmeta>";
    const std::span<const std::byte> bad_packet(
        reinterpret_cast<const std::byte*>(kNoLanguage.data()),
        kNoLanguage.size());
    MetaStore unsupported_store;
    XmpDecodeOptions preserve;
    preserve.preserve_custom_structures = true;
    const XmpDecodeResult unsupported
        = decode_xmp_packet(bad_packet, unsupported_store, EntryFlags::None,
                            preserve);
    EXPECT_EQ(unsupported.status, XmpDecodeStatus::Unsupported);

    MetaStore limited_store;
    XmpDecodeOptions limited      = preserve;
    limited.limits.max_properties = 1U;
    const XmpDecodeResult limit   = decode_xmp_packet(custom_packet(),
                                                      limited_store,
                                                      EntryFlags::None, limited);
    EXPECT_EQ(limit.status, XmpDecodeStatus::LimitExceeded);
}

}  // namespace openmeta
